/* Two boards on one CAN bus. Built twice: NODE_TESTER=1 asks, NODE_TESTER=0 answers.
 *
 * The tester sends ISO-TP requests on 0x7E0 and the ECU answers on 0x7E8. The first byte of
 * a request says what it wants:
 *   'E'  echo: the same length back, every byte after the first XOR 0x5A
 *   'B'  answer, then keep interrupts off for 5 ms, so that the receive FIFO overflows
 *   'S'  send four counters
 * Results go to the serial port as lines that tools/bxcan_renode_check.py reads.
 */
#include <string.h>

#include "board.h"
#include "board_regs.h"
#include "bxcan.h"
#include "bxcan_isotp.h"

#define ID_REQUEST 0x7E0U
#define ID_ANSWER 0x7E8U
#define ID_RAW 0x100U     /* the ECU's filter lets this in, next to 0x7E0 */
#define ID_FOREIGN 0x123U /* nobody's filter lets this in */
#define MSG_MAX 4095U

void CAN1_TX_Handler(void);
void CAN1_RX0_Handler(void);
void CAN1_SCE_Handler(void);

static bxcan_t can;
static bxcan_msg_t rx_buf[32];
static bxcan_tx_entry_t tx_buf[16];
static isotp_t tp;
static bxcan_isotp_t link;
static uint8_t tp_buf[MSG_MAX];
static uint8_t msg[MSG_MAX];
static uint32_t raw_frames;
static uint32_t foreign_frames;

void CAN1_TX_Handler(void) {
    bxcan_irq_tx(&can);
}

void CAN1_RX0_Handler(void) {
    bxcan_irq_rx0(&can);
}

void CAN1_SCE_Handler(void) {
    bxcan_irq_sce(&can);
}

static void on_other(void *ctx, const can_frame_t *f) {
    (void)ctx;
    if (f->id == ID_RAW && (f->flags & CAN_FLAG_EXT) == 0U) {
        raw_frames++;
    } else {
        foreign_frames++;
    }
}

static void line(const char *name, uint32_t value) {
    board_print(name);
    board_print(" ");
    board_print_u32(value);
    board_print("\r\n");
}

static void pump(void) {
    (void)bxcan_poll(&can);
    (void)bxcan_isotp_poll(&link, board_ms(NULL));
}

static bool start_can(void) {
    static bxcan_filter_t filter;
    static bxcan_cfg_t cfg;
    filter.kind = BXCAN_FILTER_PAIR;
    filter.id_a = NODE_TESTER ? ID_ANSWER : ID_REQUEST;
    filter.mask_or_id_b = NODE_TESTER ? ID_ANSWER : ID_RAW;
    cfg.regs = (bxcan_regs_t *)CAN1_ADDR;
    cfg.filter_regs = cfg.regs;
    cfg.filters = &filter;
    cfg.nfilters = 1;
    cfg.rx_buf = rx_buf;
    cfg.rx_cap = sizeof(rx_buf) / sizeof(rx_buf[0]);
    cfg.tx_buf = tx_buf;
    cfg.tx_cap = sizeof(tx_buf) / sizeof(tx_buf[0]);
    cfg.now_ms = board_ms;
    cfg.timeout_ms = 100;
    cfg.max_spins = 10000000;
    cfg.auto_recover = true;
    cfg.recover_wait_ms = 100;
    if (bxcan_timing_calc(BOARD_PCLK1_HZ, 500000, 875, 0, &cfg.timing) != CL_OK) {
        board_print("FAIL timing\r\n");
        return false;
    }
    line("prescaler", cfg.timing.prescaler);
    line("ts1", cfg.timing.ts1);
    line("ts2", cfg.timing.ts2);
    const cl_status_t st = bxcan_init(&can, &cfg);
    if (st != CL_OK) {
        line("FAIL bxcan_init, minus", (uint32_t)-st);
        return false;
    }
    const isotp_cfg_t tc = {
        .tx_id = NODE_TESTER ? ID_REQUEST : ID_ANSWER,
        .rx_id = NODE_TESTER ? ID_ANSWER : ID_REQUEST,
        .frame_len = 8,
        .block_size = NODE_TESTER ? 0 : 8, /* two different flow controls */
        .stmin = NODE_TESTER ? 1 : 0,
        .pad_byte = 0xCC,
        .timeout_ms = 1000,
    };
    board_can_irqs_on();
    return isotp_init(&tp, &tc, tp_buf, sizeof(tp_buf)) == CL_OK &&
           bxcan_isotp_init(&link, &can, &tp, on_other, NULL) == CL_OK;
}

#if NODE_TESTER

static void pump_for(uint32_t ms) {
    const uint32_t start = board_ms(NULL);
    while (board_ms(NULL) - start < ms) {
        pump();
        board_sleep();
    }
}

/* Send msg[0..len) and wait for the answer. NULL: none came. */
static const uint8_t *ask(size_t len, size_t *answer_len) {
    if (isotp_send(&tp, msg, len, board_ms(NULL)) != CL_OK) {
        return NULL;
    }
    const uint32_t start = board_ms(NULL);
    while (board_ms(NULL) - start < 5000U) {
        pump();
        const uint8_t *data;
        if (isotp_rx_take(&tp, &data, answer_len) == CL_OK) {
            return data; /* stays valid: the ECU says nothing more until it is asked */
        }
        board_sleep();
    }
    return NULL;
}

static bool echo(size_t len) {
    msg[0] = 'E';
    for (size_t i = 1; i < len; i++) {
        msg[i] = (uint8_t)(i * 7U + (i >> 8U));
    }
    size_t n = 0;
    const uint8_t *got = ask(len, &n);
    bool ok = got != NULL && n == len && got[0] == 'E';
    for (size_t i = 1; ok && i < len; i++) {
        ok = got[i] == (msg[i] ^ 0x5AU);
    }
    isotp_rx_release(&tp);
    line(ok ? "echo ok" : "FAIL echo", (uint32_t)len);
    return ok;
}

static void send_raw(uint32_t id, uint8_t flags, uint8_t tag) {
    can_frame_t f = {.id = id, .flags = flags, .len = 2};
    f.data[0] = tag;
    if (bxcan_send(&can, &f) != CL_OK) {
        board_print("FAIL raw send\r\n");
    }
}

static uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8U) | ((uint32_t)p[2] << 16U) |
           ((uint32_t)p[3] << 24U);
}

static void ask_counters(const char *when) {
    size_t n = 0;
    msg[0] = 'S';
    const uint8_t *got = ask(1, &n);
    board_print(when);
    board_print("\r\n");
    if (got == NULL || n != 17U) {
        board_print("FAIL counters\r\n");
        return;
    }
    line("ecu_raw", le32(&got[1]));
    line("ecu_foreign", le32(&got[5]));
    line("ecu_overruns", le32(&got[9]));
    line("ecu_ring_full", le32(&got[13]));
    isotp_rx_release(&tp);
}

static void run(void) {
    static const uint16_t sizes[] = {1, 6, 7, 8, 20, 62, 200, 1000, 4095};
    pump_for(20); /* let the ECU start */
    for (unsigned i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        (void)echo(sizes[i]);
    }

    /* The ECU's filter must stop these, 11-bit and 29-bit with the same first bits. */
    for (uint8_t i = 0; i < 5U; i++) {
        send_raw(ID_FOREIGN, 0, i);
        send_raw(ID_REQUEST << 18U, CAN_FLAG_EXT, i);
    }
    send_raw(ID_RAW, 0, 0);
    pump_for(20);
    ask_counters("after filter test");

    /* Eight frames in about 2 ms while the ECU does not look for 5 ms. The FIFO holds 3. */
    size_t n = 0;
    msg[0] = 'B';
    if (ask(1, &n) == NULL) {
        board_print("FAIL no answer to B\r\n");
    }
    isotp_rx_release(&tp);
    pump_for(2);
    for (uint8_t i = 0; i < 8U; i++) {
        send_raw(ID_RAW, 0, i);
    }
    pump_for(20);
    ask_counters("after overrun test");
    (void)echo(62); /* still healthy */

    const bxcan_stats_t s = bxcan_get_stats(&can);
    line("tester_tx_ok", s.tx_ok);
    line("tester_rx", s.rx_frames);
    line("tester_idle", bxcan_tx_idle(&can) ? 1U : 0U);
    board_print("DONE\r\n");
}

#else

static void put_le32(uint8_t *p, uint32_t v) {
    for (unsigned i = 0; i < 4U; i++) {
        p[i] = (uint8_t)(v >> (8U * i));
    }
}

static void run(void) {
    bool block = false;
    for (;;) {
        pump();
        const uint8_t *data;
        size_t len;
        if (isotp_rx_take(&tp, &data, &len) == CL_OK && isotp_tx_state(&tp) == ISOTP_TX_IDLE) {
            memcpy(msg, data, len);
            isotp_rx_release(&tp);
            if (msg[0] == 'E') {
                for (size_t i = 1; i < len; i++) {
                    msg[i] ^= 0x5AU;
                }
            } else if (msg[0] == 'S') {
                const bxcan_stats_t s = bxcan_get_stats(&can);
                put_le32(&msg[1], raw_frames);
                put_le32(&msg[5], foreign_frames);
                put_le32(&msg[9], s.rx_overruns);
                put_le32(&msg[13], s.rx_ring_full);
                len = 17;
            } else {
                block = true;
            }
            (void)isotp_send(&tp, msg, len, board_ms(NULL));
            pump();
        }
        if (block && isotp_tx_state(&tp) == ISOTP_TX_IDLE && bxcan_tx_idle(&can)) {
            block = false;
            board_block_interrupts_ms(5);
        }
        board_sleep();
    }
}

#endif

int main(void) {
    const bool crystal = board_init();
    board_print(NODE_TESTER ? "tester\r\n" : "ecu\r\n");
    if (!crystal) {
        board_print("FAIL no crystal, CAN not started\r\n");
    } else if (start_can()) {
        board_print("can up\r\n");
        run();
    }
    for (;;) {
        board_sleep();
    }
}
