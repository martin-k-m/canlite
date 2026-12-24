/* make demo: two nodes, each the bxCAN driver and ISO-TP, on the fake controller.
 *
 * Time is simulated bus time. Each frame takes as long as its bits (stuff bits and the 3 bits
 * between frames included) at the bit rate. The software takes no time. So the times below are
 * computed, not measured on a wire, and they are a best case. Exit code 1 if anything is not as
 * it should be. */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bxcan.h"
#include "bxcan_isotp.h"
#include "bxcan_model.h"
#include "canlite/can.h"

#define RX_CAP 8U
#define TX_CAP 16U
#define MSG_MAX 4095U
#define IFS_BITS 3U          /* intermission between two frames */
#define ERROR_FRAME_BITS 17U /* error flag, delimiter and intermission */
#define IDLE_BITS 11U        /* one step of a quiet bus: what bus-off recovery counts */
#define STEP_LIMIT 100000U

typedef struct {
    bxcan_model_t hw;
    bxcan_t can;
    bxcan_cfg_t cfg;
    bxcan_msg_t rx_buf[RX_CAP];
    bxcan_tx_entry_t tx_buf[TX_CAP];
    isotp_t tp;
    bxcan_isotp_t link;
    uint8_t buf[MSG_MAX];
} node_t;

static node_t a; /* sends */
static node_t b; /* receives */
static uint32_t rate;
static uint64_t now_ns;
static uint64_t busy_ns; /* time with a frame on the bus */
static bool a_fails;     /* every frame of node a is hit by an error */
static uint8_t msg[MSG_MAX];

static void check(bool ok, const char *what) {
    if (!ok) {
        (void)fprintf(stderr, "demo FAILED: %s\n", what);
        exit(EXIT_FAILURE);
    }
}

static uint32_t now_ms(void *ctx) {
    (void)ctx;
    return (uint32_t)(now_ns / 1000000U);
}

static uint64_t bits_ns(uint64_t bits) {
    return bits * 1000000000U / rate;
}

static uint64_t now_us(void) {
    return now_ns / 1000U;
}

static void node_start(node_t *n, uint32_t tx_id, uint32_t rx_id) {
    static const bxcan_filter_t accept_all[1] = {{.kind = BXCAN_FILTER_ALL}};
    memset(n, 0, sizeof(*n));
    bxcan_model_init(&n->hw);
    n->cfg.regs = &n->hw.window;
    n->cfg.filter_regs = &n->hw.window;
    const uint16_t sample = (rate == 1000000U) ? 750U : 875U; /* 8 clocks per bit at 1M */
    check(bxcan_timing_calc(8000000, rate, sample, 0, &n->cfg.timing) == CL_OK, "bit timing");
    n->cfg.filters = accept_all;
    n->cfg.nfilters = 1;
    n->cfg.rx_buf = n->rx_buf;
    n->cfg.rx_cap = RX_CAP;
    n->cfg.tx_buf = n->tx_buf;
    n->cfg.tx_cap = TX_CAP;
    n->cfg.now_ms = now_ms;
    n->cfg.timeout_ms = 10;
    n->cfg.max_spins = 1000;
    n->cfg.auto_recover = true;
    check(bxcan_init(&n->can, &n->cfg) == CL_OK, "bxcan_init");
    const isotp_cfg_t c = {.tx_id = tx_id,
                           .rx_id = rx_id,
                           .frame_len = 8,
                           .pad_byte = 0xCC,
                           .timeout_ms = 100};
    check(isotp_init(&n->tp, &c, n->buf, sizeof(n->buf)) == CL_OK, "isotp_init");
    check(bxcan_isotp_init(&n->link, &n->can, &n->tp, NULL, NULL) == CL_OK, "bxcan_isotp_init");
}

static void bus_start(uint32_t bitrate) {
    rate = bitrate;
    now_ns = 0;
    busy_ns = 0;
    a_fails = false;
    bxcan_model_reset_all();
    node_start(&a, 0x7E0, 0x7E8);
    node_start(&b, 0x7E8, 0x7E0);
}

/* The interrupt handlers, for as long as a line is high. */
static void interrupts(node_t *n) {
    for (unsigned i = 0; i < 100U; i++) {
        const unsigned lines = bxcan_model_irq_lines(&n->hw);
        if ((lines & BXM_IRQ_TX) != 0U) {
            bxcan_irq_tx(&n->can);
        } else if ((lines & BXM_IRQ_RX0) != 0U) {
            bxcan_irq_rx0(&n->can);
        } else if ((lines & BXM_IRQ_SCE) != 0U) {
            bxcan_irq_sce(&n->can);
        } else {
            return;
        }
    }
    check(false, "an interrupt line stays high");
}

static uint64_t frame_bits(const can_frame_t *f) {
    static can_bits_t wire;
    check(can_encode_bits(f, true, &wire) == CL_OK, "can_encode_bits");
    return wire.n;
}

/* One turn of both main loops, then one frame on the bus, or a short silence. */
static void step(void) {
    node_t *const nodes[2] = {&a, &b};
    for (unsigned i = 0; i < 2U; i++) {
        interrupts(nodes[i]);
        (void)bxcan_poll(&nodes[i]->can);
        (void)bxcan_isotp_poll(&nodes[i]->link, now_ms(NULL));
    }
    if (a_fails && bxcan_model_on_bus(&a.hw) && bxcan_model_next_box(&a.hw) >= 0) {
        can_frame_t f;
        const int box = bxcan_model_tx_start(&a.hw);
        bxcan_model_box_frame(&a.hw, box, &f);
        now_ns += bits_ns(frame_bits(&f) + ERROR_FRAME_BITS);
        bxcan_model_set_counters(&a.hw, a.hw.tec + 8U, a.hw.rec);
        bxcan_model_tx_end(&a.hw, box, false);
    } else {
        bxcan_model_t *const hw[2] = {&a.hw, &b.hw};
        can_frame_t f;
        bool acked = false;
        if (bxcan_model_bus(hw, 2, &f, &acked) >= 0) {
            check(acked, "a frame was not acknowledged");
            const uint64_t ns = bits_ns(frame_bits(&f) + IFS_BITS);
            now_ns += ns;
            busy_ns += ns;
        } else {
            now_ns += bits_ns(IDLE_BITS);
            bxcan_model_quiet(&a.hw, 1);
        }
    }
    interrupts(&a);
    interrupts(&b);
}

/* Send len bytes from a to b. Returns the time from isotp_send until b has the whole message. */
static uint64_t transfer(size_t len) {
    const uint64_t t0 = now_ns;
    check(isotp_send(&a.tp, msg, len, now_ms(NULL)) == CL_OK, "isotp_send");
    const uint8_t *got = NULL;
    size_t n = 0;
    for (unsigned i = 0; isotp_rx_take(&b.tp, &got, &n) != CL_OK; i++) {
        check(i < STEP_LIMIT, "the message did not arrive");
        step();
    }
    const uint64_t took = now_ns - t0;
    check(n == len && memcmp(got, msg, len) == 0, "the message arrived changed");
    isotp_rx_release(&b.tp);
    for (unsigned i = 0; isotp_tx_state(&a.tp) != ISOTP_TX_IDLE; i++) {
        check(i < STEP_LIMIT, "the send did not end");
        step();
    }
    check(isotp_tx_result(&a.tp) == CL_OK, "the send did not end with CL_OK");
    check(a.hw.violations == 0 && b.hw.violations == 0, "the driver broke a register rule");
    return took;
}

static void show_transfers(void) {
    static const size_t sizes[] = {7, 62, 500, 4095};
    static const uint32_t rates[] = {125000, 500000, 1000000};
    (void)printf("1. ISO-TP transfers, node A to node B (block size 0, STmin 0)\n\n");
    (void)printf("   bit rate   bytes    latency us    payload kbit/s\n");
    for (size_t r = 0; r < sizeof(rates) / sizeof(rates[0]); r++) {
        bus_start(rates[r]);
        for (size_t s = 0; s < sizeof(sizes) / sizeof(sizes[0]); s++) {
            const uint64_t us = transfer(sizes[s]) / 1000U;
            const uint64_t tenths = (uint64_t)sizes[s] * 80000U / us; /* 0.1 kbit/s */
            (void)printf("   %7luk   %5zu   %11llu   %12llu.%llu\n",
                         (unsigned long)(rates[r] / 1000U), sizes[s], (unsigned long long)us,
                         (unsigned long long)(tenths / 10U), (unsigned long long)(tenths % 10U));
        }
    }
}

static void show_bus_off(void) {
    bus_start(500000);
    (void)printf("\n2. Bus-off in the middle of a 500 byte message, 500k\n\n");
    check(isotp_send(&a.tp, msg, 500, now_ms(NULL)) == CL_OK, "isotp_send");
    for (unsigned i = 0; i < 20U; i++) {
        step();
    }
    a_fails = true;
    (void)printf("   %8llu us  every frame of node A now fails\n", (unsigned long long)now_us());
    for (unsigned i = 0; !bxcan_errors(&a.can).bus_off; i++) {
        check(i < STEP_LIMIT, "no bus-off");
        step();
    }
    const uint64_t off_ns = now_ns;
    a_fails = false;
    (void)printf("   %8llu us  node A is bus-off (TEC above 255)\n", (unsigned long long)now_us());
    step();
    check(isotp_tx_state(&a.tp) == ISOTP_TX_IDLE && isotp_tx_result(&a.tp) == CL_ERR_BUS_OFF,
          "the send did not report bus-off");
    (void)printf("   %8llu us  node A, the send: %s\n", (unsigned long long)now_us(),
                 cl_status_str(isotp_tx_result(&a.tp)));
    for (unsigned i = 0; bxcan_poll(&a.can) != CL_OK; i++) {
        check(i < STEP_LIMIT, "no recovery");
        step();
    }
    (void)printf("   %8llu us  node A is back, %llu us after bus-off\n",
                 (unsigned long long)now_us(), (unsigned long long)((now_ns - off_ns) / 1000U));
    for (unsigned i = 0; isotp_rx_state(&b.tp) != ISOTP_RX_IDLE; i++) {
        check(i < STEP_LIMIT, "node B still waits");
        step();
    }
    const cl_status_t rx = isotp_rx_error(&b.tp);
    check(rx == CL_ERR_TIMEOUT, "node B did not give up the half message");
    (void)printf("   %8llu us  node B, the half message: %s\n", (unsigned long long)now_us(),
                 cl_status_str(rx));
    const uint64_t us = transfer(500) / 1000U;
    (void)printf("   %8llu us  sent again: 500 bytes arrived in %llu us, CL_OK\n",
                 (unsigned long long)now_us(), (unsigned long long)us);
}

static void show_load(void) {
    static const uint32_t rates[] = {125000, 500000, 1000000};
    (void)printf("\n3. Bus load: one 62 byte message every 100 ms, for 1 s\n\n");
    (void)printf("   bit rate   bus load\n");
    for (size_t r = 0; r < sizeof(rates) / sizeof(rates[0]); r++) {
        bus_start(rates[r]);
        for (uint64_t k = 0; k < 10U; k++) {
            (void)transfer(62);
            while (now_ns < (k + 1U) * 100000000U) {
                step();
            }
        }
        const uint64_t tenths = busy_ns * 1000U / now_ns; /* 0.1 percent */
        (void)printf("   %7luk   %5llu.%llu %%\n", (unsigned long)(rates[r] / 1000U),
                     (unsigned long long)(tenths / 10U), (unsigned long long)(tenths % 10U));
    }
}

int main(void) {
    for (size_t i = 0; i < sizeof(msg); i++) {
        msg[i] = (uint8_t)(i * 7U + (i >> 8U));
    }
    (void)printf("Two bxCAN driver nodes on a fake controller. No board, no wire.\n");
    (void)printf("Times are simulated bus time, computed from bit counts. Software takes\nno time.\n\n");
    show_transfers();
    show_bus_off();
    show_load();
    return EXIT_SUCCESS;
}
