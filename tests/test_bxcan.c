/* The bxCAN driver against the fake controller in models/bxcan_model.c. */
#include <stdatomic.h>
#include <string.h>

#include "bxcan.h"
#include "bxcan_isotp.h"
#include "bxcan_model.h"
#include "minitest.h"
#include "tests.h"

#define RX_CAP 8U
#define TX_CAP 16U

typedef struct {
    bxcan_model_t hw;
    bxcan_t can;
    bxcan_cfg_t cfg;
    bxcan_msg_t rx_buf[RX_CAP];
    bxcan_tx_entry_t tx_buf[TX_CAP];
} node_t;

static node_t na;
static node_t nb;
static uint32_t clock_ms;
static uint32_t clock_step; /* how far each look at the clock moves it */

static const bxcan_filter_t accept_all[1] = {{.kind = BXCAN_FILTER_ALL}};

static uint32_t fake_now(void *ctx) {
    (void)ctx;
    clock_ms += clock_step;
    return clock_ms;
}

/* Run the handlers as the interrupt controller would: while a line is high. Returns how many
 * calls it took; 100 means a line never went low, which on a chip hangs the program. */
static unsigned serve(node_t *n) {
    unsigned calls = 0;
    for (unsigned lines = bxcan_model_irq_lines(&n->hw); lines != 0U && calls < 100U;
         lines = bxcan_model_irq_lines(&n->hw)) {
        calls++;
        if ((lines & BXM_IRQ_TX) != 0U) {
            bxcan_irq_tx(&n->can);
        } else if ((lines & BXM_IRQ_RX0) != 0U) {
            bxcan_irq_rx0(&n->can);
        } else {
            bxcan_irq_sce(&n->can);
        }
    }
    return calls;
}

static void fresh_start(void) {
    bxcan_model_reset_all();
    clock_ms = 1000;
    clock_step = 0;
}

static void node_prepare(node_t *n) {
    memset(n, 0, sizeof(*n));
    bxcan_model_init(&n->hw);
    n->cfg.regs = &n->hw.window;
    n->cfg.filter_regs = &n->hw.window;
    (void)bxcan_timing_calc(8000000, 500000, 875, 0, &n->cfg.timing);
    n->cfg.filters = accept_all;
    n->cfg.nfilters = 1;
    n->cfg.rx_buf = n->rx_buf;
    n->cfg.rx_cap = RX_CAP;
    n->cfg.tx_buf = n->tx_buf;
    n->cfg.tx_cap = TX_CAP;
    n->cfg.now_ms = fake_now;
    n->cfg.timeout_ms = 10;
    n->cfg.max_spins = 1000;
}

static void node_start(node_t *n) {
    node_prepare(n);
    CHECK(bxcan_init(&n->can, &n->cfg) == CL_OK);
}

static can_frame_t frame(uint32_t id, uint8_t flags, uint8_t len, uint8_t first) {
    can_frame_t f;
    memset(&f, 0, sizeof(f));
    f.id = id;
    f.flags = flags;
    f.len = len;
    for (unsigned i = 0; i < len; i++) {
        f.data[i] = (uint8_t)(first + i);
    }
    return f;
}

static cl_status_t send_id(node_t *n, uint32_t id, uint8_t tag) {
    const can_frame_t f = frame(id, 0, 1, tag);
    return bxcan_send(&n->can, &f);
}

/* The next frame leaves node n and somebody acknowledges it. */
static can_frame_t send_one(node_t *n) {
    can_frame_t f;
    memset(&f, 0, sizeof(f));
    f.id = 0xFFFFFFFFU;
    const int box = bxcan_model_tx_start(&n->hw);
    if (box >= 0) {
        bxcan_model_box_frame(&n->hw, box, &f);
        bxcan_model_tx_end(&n->hw, box, true);
    }
    (void)serve(n);
    return f;
}

/* ---- bit timing ---- */

static void test_timing_known_values(void) {
    bxcan_timing_t t;
    /* 8 MHz crystal, 500 kbit/s: 16 quanta, sample after 14 of them. */
    REQUIRE(bxcan_timing_calc(8000000, 500000, 875, 0, &t) == CL_OK);
    CHECK(t.prescaler == 1 && t.ts1 == 13 && t.ts2 == 2 && t.sjw == 2);
    CHECK(t.sample_permille == 875 && t.error_ppm == 0 && t.bitrate == 500000);
    /* 42 MHz, the usual APB1 clock of an F407 at 168 MHz. */
    REQUIRE(bxcan_timing_calc(42000000, 500000, 875, 0, &t) == CL_OK);
    CHECK(t.prescaler == 6 && t.ts1 == 11 && t.ts2 == 2 && t.sample_permille == 857);
    REQUIRE(bxcan_timing_calc(42000000, 1000000, 750, 0, &t) == CL_OK);
    CHECK((uint32_t)t.prescaler * (1U + t.ts1 + t.ts2) == 42U);
}

static void test_timing_refuses(void) {
    bxcan_timing_t t;
    /* 27 clocks per bit (3 x 9) would be 1.2% off, but a sample point near 87.5% then needs
     * TS2 = 1, which the calculator does not use. Next best: 26 clocks (2 x 13), 2.6% off. */
    CHECK(bxcan_timing_calc(8000000, 300000, 875, 5000, &t) == CL_ERR_RANGE);
    CHECK(bxcan_timing_calc(8000000, 300000, 875, 30000, &t) == CL_OK);
    CHECK(t.prescaler == 2 && t.ts1 + t.ts2 == 12 && t.error_ppm == 25642);
    /* 8 quanta at least: 1 Mbit/s needs an 8 MHz clock. */
    CHECK(bxcan_timing_calc(4000000, 1000000, 875, 100000, &t) == CL_ERR_RANGE);
    CHECK(bxcan_timing_calc(42000000, 1000, 875, 0, &t) == CL_ERR_RANGE);  /* prescaler > 1024 */
    CHECK(bxcan_timing_calc(8000000, 500000, 100, 0, &t) == CL_ERR_RANGE); /* sample point */
    CHECK(bxcan_timing_calc(0, 500000, 875, 0, &t) == CL_ERR_RANGE);
    CHECK(bxcan_timing_calc(8000000, 0, 875, 0, &t) == CL_ERR_RANGE);
    CHECK(bxcan_timing_calc(8000000, 1000001, 875, 0, &t) == CL_ERR_RANGE);
    CHECK(bxcan_timing_calc(8000000, 500000, 875, 0, NULL) == CL_ERR_ARG);
}

/* Try every setting the registers allow and see that nothing beats the calculator. */
static void test_timing_against_every_setting(void) {
    static const uint32_t clocks[] = {8000000, 16000000, 30000000, 36000000, 42000000, 45000000};
    static const uint32_t rates[] = {33333,  50000,  83333,  100000, 125000,
                                     250000, 500000, 800000, 1000000};
    for (size_t c = 0; c < sizeof(clocks) / sizeof(clocks[0]); c++) {
        for (size_t r = 0; r < sizeof(rates) / sizeof(rates[0]); r++) {
            double best = 1e9;
            for (unsigned brp = 1; brp <= 1024U; brp++) {
                for (unsigned q = BXCAN_MIN_QUANTA; q <= BXCAN_MAX_QUANTA; q++) {
                    bool usable = false;
                    for (unsigned ts2 = 2; ts2 <= 8U && ts2 + 2U <= q; ts2++) {
                        const unsigned ts1 = q - 1U - ts2;
                        const unsigned sp = ((1U + ts1) * 1000U + q / 2U) / q;
                        usable = usable || (ts1 <= 16U && sp >= 825U && sp <= 925U);
                    }
                    const double got = (double)clocks[c] / ((double)brp * (double)q);
                    double err = (got / (double)rates[r] - 1.0) * 1e6;
                    err = (err < 0.0) ? -err : err;
                    if (usable && err < best) {
                        best = err;
                    }
                }
            }
            bxcan_timing_t t;
            const cl_status_t st = bxcan_timing_calc(clocks[c], rates[r], 875, 20000, &t);
            CHECK((st == CL_OK) == (best <= 20000.0));
            if (st != CL_OK) {
                continue;
            }
            CHECK((double)t.error_ppm >= best - 0.001 && (double)t.error_ppm <= best + 1.001);
            const double real = (double)clocks[c] / ((double)t.prescaler * (1.0 + t.ts1 + t.ts2));
            CHECK((double)t.bitrate >= real - 0.501 && (double)t.bitrate <= real + 0.501);
            CHECK(t.ts1 <= 16 && t.ts2 >= 2 && t.ts2 <= 8 && t.sjw <= t.ts2 && t.sjw <= 4);
        }
    }
}

/* ---- init ---- */

static void test_init_registers(void) {
    fresh_start();
    node_start(&na);
    CHECK(na.hw.violations == 0);
    CHECK(na.hw.reg[offsetof(bxcan_regs_t, BTR) / 4U] == 0x011C0000U); /* 13, 2, 2, 1, minus one */
    CHECK((na.hw.reg[0] & (BXCAN_MCR_INRQ | BXCAN_MCR_SLEEP | BXCAN_MCR_ABOM | BXCAN_MCR_NART |
                           BXCAN_MCR_TXFP)) == 0U);
    CHECK((na.hw.reg[1] & (BXCAN_MSR_INAK | BXCAN_MSR_SLAK)) == 0U);
    CHECK(bxcan_model_on_bus(&na.hw));
    /* The filter bank split between CAN1 and CAN2 survived. */
    CHECK(na.hw.reg[offsetof(bxcan_regs_t, FMR) / 4U] == 0x2A1C0E00U);
}

static void test_init_timeouts(void) {
    /* No peripheral clock: every register reads 0. */
    fresh_start();
    node_prepare(&na);
    na.hw.dead = true;
    clock_step = 1;
    CHECK(bxcan_init(&na.can, &na.cfg) == CL_ERR_TIMEOUT);
    CHECK(clock_ms <= 1000U + na.cfg.timeout_ms + 2U);
    CHECK(send_id(&na, 1, 0) == CL_ERR_STATE);
    CHECK(bxcan_poll(&na.can) == CL_ERR_STATE);

    /* RX pin stuck low: init mode works, joining the bus does not. */
    fresh_start();
    node_prepare(&na);
    na.hw.bus_stuck_dominant = true;
    clock_step = 1;
    CHECK(bxcan_init(&na.can, &na.cfg) == CL_ERR_TIMEOUT);
    CHECK((na.hw.reg[0] & BXCAN_MCR_INRQ) != 0U);
    CHECK(na.hw.reg[offsetof(bxcan_regs_t, IER) / 4U] == 0U);

    /* The clock stands still too: the second limit ends the wait. */
    fresh_start();
    node_prepare(&na);
    na.hw.dead = true;
    CHECK(bxcan_init(&na.can, &na.cfg) == CL_ERR_TIMEOUT);

    /* Slow but alive, and the millisecond clock wraps in the middle. */
    fresh_start();
    node_prepare(&na);
    na.hw.mode_delay = 6;
    clock_ms = 0xFFFFFFFCU;
    clock_step = 1;
    CHECK(bxcan_init(&na.can, &na.cfg) == CL_OK);
}

static void test_init_refuses_bad_config(void) {
    fresh_start();
    node_prepare(&na);
    bxcan_cfg_t c = na.cfg;
    c.nfilters = 0; /* a controller without filters receives nothing: refuse, do not wonder */
    CHECK(bxcan_init(&na.can, &c) == CL_ERR_ARG);
    c = na.cfg;
    c.rx_cap = 6;
    CHECK(bxcan_init(&na.can, &c) == CL_ERR_ARG);
    c = na.cfg;
    c.timing.sjw = 3; /* longer than ts2 */
    CHECK(bxcan_init(&na.can, &c) == CL_ERR_ARG);
    c = na.cfg;
    c.tx_cap = BXCAN_TXQ_MAX + 1U;
    CHECK(bxcan_init(&na.can, &c) == CL_ERR_ARG);
    const bxcan_filter_t bad = {.kind = BXCAN_FILTER_MASK, .id_a = 0x800, .mask_or_id_b = 0x7FF};
    c = na.cfg;
    c.filters = &bad; /* 0x800 needs CAN_FLAG_EXT */
    CHECK(bxcan_init(&na.can, &c) == CL_ERR_ARG);
    CHECK(bxcan_init(&na.can, NULL) == CL_ERR_ARG);
}

/* ---- receive ---- */

static bool hears(node_t *n, uint32_t id, uint8_t flags) {
    const can_frame_t f = frame(id, flags, 2, 0x40);
    can_frame_t got;
    const bool in = bxcan_model_rx(&n->hw, &f);
    (void)serve(n);
    const bool out = bxcan_recv(&n->can, &got) == CL_OK;
    CHECK(in == out);
    if (out) {
        CHECK(got.id == id && got.flags == flags && got.len == 2);
    }
    return out;
}

static void test_filters(void) {
    static const bxcan_filter_t set[] = {
        {.kind = BXCAN_FILTER_PAIR, .id_a = 0x7E0, .mask_or_id_b = 0x100},
        {.kind = BXCAN_FILTER_MASK, .id_a = 0x120, .mask_or_id_b = 0x7F0},
        {.kind = BXCAN_FILTER_MASK,
         .flags = CAN_FLAG_EXT,
         .id_a = 0x18DAF100,
         .mask_or_id_b = 0x1FFFFF00},
        {.kind = BXCAN_FILTER_PAIR, .flags = CAN_FLAG_RTR, .id_a = 0x55, .mask_or_id_b = 0x55},
    };
    fresh_start();
    node_prepare(&na);
    na.cfg.filters = set;
    na.cfg.nfilters = 4;
    REQUIRE(bxcan_init(&na.can, &na.cfg) == CL_OK);
    CHECK(na.hw.violations == 0);
    CHECK(hears(&na, 0x7E0, 0));
    CHECK(hears(&na, 0x100, 0));
    CHECK(!hears(&na, 0x7E1, 0));
    CHECK(!hears(&na, 0x101, 0));
    CHECK(!hears(&na, 0x7E0, CAN_FLAG_RTR));
    CHECK(hears(&na, 0x120, 0));
    CHECK(hears(&na, 0x12F, 0));
    CHECK(!hears(&na, 0x130, 0));
    /* A 29-bit frame whose top 11 bits are 0x120 is not frame 0x120. */
    CHECK(!hears(&na, 0x120U << 18U, CAN_FLAG_EXT));
    CHECK(!hears(&na, 0x120, CAN_FLAG_RTR));
    CHECK(hears(&na, 0x18DAF110, CAN_FLAG_EXT));
    CHECK(!hears(&na, 0x18DAF210, CAN_FLAG_EXT));
    CHECK(hears(&na, 0x55, CAN_FLAG_RTR));
    CHECK(!hears(&na, 0x55, 0));
}

/* CAN2 has no filter registers. Its driver must use CAN1's, and leave CAN1's banks alone. */
static void test_filters_of_can2(void) {
    fresh_start();
    node_start(&na);
    node_prepare(&nb);
    nb.cfg.filter_regs = &na.hw.window;
    nb.cfg.first_bank = 14;
    REQUIRE(bxcan_init(&nb.can, &nb.cfg) == CL_OK);
    CHECK(na.hw.reg[offsetof(bxcan_regs_t, FA1R) / 4U] == ((1U << 14U) | 1U));
    CHECK(hears(&na, 0x222, 0));
    CHECK(na.hw.violations == 0 && nb.hw.violations == 0);
}

static void test_rx_contents(void) {
    fresh_start();
    node_start(&na);
    can_frame_t f = frame(0x1ABCDEF0, CAN_FLAG_EXT, 8, 0x11);
    can_frame_t got;
    CHECK(bxcan_recv(&na.can, &got) == CL_AGAIN);
    CHECK(bxcan_model_rx(&na.hw, &f));
    CHECK(serve(&na) < 10U);
    REQUIRE(bxcan_recv(&na.can, &got) == CL_OK);
    CHECK(can_frame_equal(&f, &got));
    /* Length code 15 is legal on the wire and means 8 bytes. */
    f = frame(0x10, 0, 8, 1);
    f.len = 15;
    CHECK(bxcan_model_rx(&na.hw, &f));
    (void)serve(&na);
    REQUIRE(bxcan_recv(&na.can, &got) == CL_OK);
    CHECK(got.len == 8 && got.data[7] == 8);
}

static void test_rx_order_and_slow_release(void) {
    fresh_start();
    node_start(&na);
    na.hw.release_delay = 4;
    for (uint8_t i = 0; i < 3U; i++) {
        const can_frame_t f = frame(0x100U + i, 0, 1, i);
        CHECK(bxcan_model_rx(&na.hw, &f));
    }
    CHECK(serve(&na) < 50U);
    for (uint8_t i = 0; i < 3U; i++) {
        can_frame_t got;
        REQUIRE(bxcan_recv(&na.can, &got) == CL_OK);
        CHECK(got.id == 0x100U + i && got.data[0] == i);
    }
    can_frame_t none;
    CHECK(bxcan_recv(&na.can, &none) == CL_AGAIN);
}

static void test_rx_fifo_overrun_is_counted(void) {
    fresh_start();
    node_start(&na);
    for (uint8_t i = 0; i < 5U; i++) {
        const can_frame_t f = frame(0x100, 0, 1, i);
        (void)bxcan_model_rx(&na.hw, &f);
    }
    (void)serve(&na);
    CHECK(bxcan_get_stats(&na.can).rx_overruns == 1);
    CHECK(bxcan_get_stats(&na.can).rx_frames == 3);
    can_frame_t got;
    /* RFLM = 0: the third place was overwritten, the first two are the oldest. */
    CHECK(bxcan_recv(&na.can, &got) == CL_OK && got.data[0] == 0);
    CHECK(bxcan_recv(&na.can, &got) == CL_OK && got.data[0] == 1);
    CHECK(bxcan_recv(&na.can, &got) == CL_OK && got.data[0] == 4);
}

/* The hardware overruns at the worst moment: after the handler looked at the flags. */
typedef struct {
    node_t *n;
    unsigned at; /* which access from now */
} overrun_plan_t;

static void overrun_hook(void *ctx, bool irq_ok) {
    (void)irq_ok;
    overrun_plan_t *p = ctx;
    if (p->at == 0U) {
        return;
    }
    p->at--;
    if (p->at == 0U) {
        const can_frame_t f = frame(0x100, 0, 1, 99);
        (void)bxcan_model_rx(&p->n->hw, &f);
    }
}

static void test_rx_overrun_during_handler_is_not_lost(void) {
    for (unsigned at = 1; at <= 20U; at++) {
        fresh_start();
        node_start(&na);
        for (uint8_t i = 0; i < 3U; i++) {
            const can_frame_t f = frame(0x100, 0, 1, i);
            (void)bxcan_model_rx(&na.hw, &f);
        }
        overrun_plan_t plan = {.n = &na, .at = at};
        bxcan_model_set_hook(overrun_hook, &plan);
        (void)serve(&na);
        const bxcan_stats_t s = bxcan_get_stats(&na.can);
        /* The fourth frame either found a place or was counted as an overrun. */
        CHECK(s.rx_frames + s.rx_overruns == 4U || plan.at > 0U);
    }
}

static void test_rx_ring_full(void) {
    fresh_start();
    node_start(&na);
    for (uint8_t i = 0; i < RX_CAP + 2U; i++) {
        const can_frame_t f = frame(0x100, 0, 1, i);
        (void)bxcan_model_rx(&na.hw, &f);
        CHECK(serve(&na) < 100U); /* the FIFO is emptied even if there is no room */
    }
    CHECK(bxcan_get_stats(&na.can).rx_ring_full == 2);
    for (uint8_t i = 0; i < RX_CAP; i++) {
        can_frame_t got;
        REQUIRE(bxcan_recv(&na.can, &got) == CL_OK);
        CHECK(got.data[0] == i);
    }
}

/* ---- transmit ---- */

static void test_tx_contents(void) {
    fresh_start();
    node_start(&na);
    const can_frame_t want[] = {
        frame(0x7E0, 0, 8, 0x10),
        frame(0x1ABCDEF0, CAN_FLAG_EXT, 5, 0x20),
        frame(0x123, CAN_FLAG_RTR, 0, 0),
        frame(0, 0, 0, 0),
    };
    for (size_t i = 0; i < sizeof(want) / sizeof(want[0]); i++) {
        CHECK(bxcan_tx_idle(&na.can));
        CHECK(bxcan_send(&na.can, &want[i]) == CL_OK);
        CHECK(!bxcan_tx_idle(&na.can));
        const can_frame_t got = send_one(&na);
        CHECK(can_frame_equal(&got, &want[i]));
    }
    CHECK(bxcan_tx_idle(&na.can));
    CHECK(bxcan_get_stats(&na.can).tx_ok == 4);
    CHECK(na.hw.violations == 0);
}

static void test_tx_refuses(void) {
    fresh_start();
    node_start(&na);
    can_frame_t f = frame(0x800, 0, 1, 0);
    CHECK(bxcan_send(&na.can, &f) == CL_ERR_RANGE);
    f = frame(1, 0, 9, 0);
    CHECK(bxcan_send(&na.can, &f) == CL_ERR_RANGE);
    f = frame(1, CAN_FLAG_FD, 8, 0);
    CHECK(bxcan_send(&na.can, &f) == CL_ERR_RANGE);
    CHECK(bxcan_send(&na.can, NULL) == CL_ERR_ARG);
    for (unsigned i = 0; i < TX_CAP; i++) {
        CHECK(send_id(&na, 0x200U + i, 0) == CL_OK);
    }
    CHECK(send_id(&na, 0x001, 0) == CL_ERR_BUSY);
}

static void test_tx_urgent_frame_overtakes(void) {
    fresh_start();
    node_start(&na);
    CHECK(send_id(&na, 0x700, 0) == CL_OK);
    CHECK(send_id(&na, 0x701, 0) == CL_OK);
    CHECK(send_id(&na, 0x702, 0) == CL_OK);
    const int on_wire = bxcan_model_tx_start(&na.hw); /* 0x700 is going out right now */
    CHECK(send_id(&na, 0x001, 0) == CL_OK);
    (void)serve(&na);
    bxcan_model_tx_end(&na.hw, on_wire, true);
    (void)serve(&na);
    /* Without the abort 0x701 and 0x702 would go first. */
    CHECK(send_one(&na).id == 0x001);
    CHECK(send_one(&na).id == 0x701);
    CHECK(send_one(&na).id == 0x702);
    CHECK(bxcan_tx_idle(&na.can));
    const bxcan_stats_t s = bxcan_get_stats(&na.can);
    CHECK(s.tx_ok == 4 && s.tx_requeued == 1 && s.tx_discarded == 0);
}

static void test_tx_less_urgent_frame_does_not_abort(void) {
    fresh_start();
    node_start(&na);
    for (uint32_t id = 0x100; id < 0x104U; id++) {
        CHECK(send_id(&na, id, 0) == CL_OK);
    }
    (void)serve(&na);
    CHECK(bxcan_get_stats(&na.can).tx_requeued == 0);
    for (uint32_t id = 0x100; id < 0x104U; id++) {
        CHECK(send_one(&na).id == id);
    }
}

/* All three mailboxes hold one frame each, the least urgent is on the wire when it is
 * aborted, and it gets through. It must not be sent again. */
static void test_tx_abort_loses_the_race(void) {
    for (int ok = 0; ok <= 1; ok++) {
        fresh_start();
        node_start(&na);
        CHECK(send_id(&na, 0x702, 7) == CL_OK);
        const int on_wire = bxcan_model_tx_start(&na.hw);
        CHECK(send_id(&na, 0x700, 0) == CL_OK);
        CHECK(send_id(&na, 0x701, 0) == CL_OK);
        CHECK(send_id(&na, 0x001, 0) == CL_OK); /* aborts 0x702 */
        CHECK(na.hw.abort_asked[on_wire]);
        bxcan_model_tx_end(&na.hw, on_wire, ok == 1);
        (void)serve(&na);
        CHECK(send_one(&na).id == 0x001);
        CHECK(send_one(&na).id == 0x700);
        CHECK(send_one(&na).id == 0x701);
        const can_frame_t last = send_one(&na);
        CHECK((ok == 1) ? (last.id == 0xFFFFFFFFU) : (last.id == 0x702 && last.data[0] == 7));
        CHECK(bxcan_tx_idle(&na.can));
        CHECK(bxcan_get_stats(&na.can).tx_ok == 4);
    }
}

/* Same identifier: they must leave in the order of the calls, also when mailbox 0 becomes free
 * while mailbox 1 still waits, and also after an abort. */
static void test_tx_same_id_keeps_order(void) {
    fresh_start();
    node_start(&na);
    CHECK(send_id(&na, 0x010, 0) == CL_OK);
    for (uint8_t i = 0; i < 6U; i++) {
        CHECK(send_id(&na, 0x7E0, i) == CL_OK);
    }
    CHECK(send_one(&na).id == 0x010);
    CHECK(send_one(&na).data[0] == 0);
    CHECK(send_id(&na, 0x011, 0) == CL_OK);
    CHECK(send_id(&na, 0x012, 0) == CL_OK);
    CHECK(send_id(&na, 0x013, 0) == CL_OK); /* pushes 0x7E0 number 1 out of its mailbox */
    (void)serve(&na);
    CHECK(bxcan_get_stats(&na.can).tx_requeued == 1);
    for (uint32_t id = 0x011; id <= 0x013U; id++) {
        CHECK(send_one(&na).id == id);
    }
    for (uint8_t i = 1; i < 6U; i++) {
        const can_frame_t f = send_one(&na);
        CHECK(f.id == 0x7E0 && f.data[0] == i);
    }
    CHECK(bxcan_tx_idle(&na.can));
}

static void test_tx_priority_across_formats(void) {
    fresh_start();
    node_start(&na);
    /* On the wire 11-bit data beats 11-bit remote beats 29-bit with the same first 11 bits. */
    const can_frame_t order[] = {
        frame(0x123, 0, 1, 0),
        frame(0x123, CAN_FLAG_RTR, 0, 0),
        frame(0x123U << 18U, CAN_FLAG_EXT, 1, 0),
        frame((0x123U << 18U) | 1U, CAN_FLAG_EXT, 1, 0),
        frame(0x124, 0, 1, 0),
    };
    for (size_t i = 5; i > 0U; i--) {
        CHECK(bxcan_send(&na.can, &order[i - 1U]) == CL_OK);
        (void)serve(&na);
    }
    for (size_t i = 0; i < 5U; i++) {
        const can_frame_t f = send_one(&na);
        CHECK(can_frame_equal(&f, &order[i]));
    }
}

static void test_tx_flush(void) {
    fresh_start();
    node_start(&na);
    for (unsigned i = 0; i < 5U; i++) {
        CHECK(send_id(&na, 0x100U + i, 0) == CL_OK);
    }
    bxcan_tx_flush(&na.can);
    (void)serve(&na);
    CHECK(bxcan_tx_idle(&na.can));
    CHECK(send_one(&na).id == 0xFFFFFFFFU);
    CHECK(bxcan_get_stats(&na.can).tx_discarded == 5);
    CHECK(send_id(&na, 0x100, 0) == CL_OK);
    CHECK(send_one(&na).id == 0x100);
}

/* ---- errors ---- */

/* Nobody else on the bus: no acknowledge. The node becomes error-passive, never bus-off. */
static void test_lone_node(void) {
    fresh_start();
    node_start(&na);
    CHECK(send_id(&na, 0x100, 0) == CL_OK);
    bxcan_model_t *const alone[1] = {&na.hw};
    for (unsigned i = 0; i < 100U; i++) {
        can_frame_t f;
        bool acked = true;
        CHECK(bxcan_model_bus(alone, 1, &f, &acked) == 0);
        CHECK(!acked);
        CHECK(serve(&na) < 100U); /* the error interrupt does not repeat for ever */
    }
    const bxcan_errors_t e = bxcan_errors(&na.can);
    CHECK(e.tec == 128 && e.warning && e.passive && !e.bus_off && e.last_error == 3);
    const bxcan_stats_t s = bxcan_get_stats(&na.can);
    CHECK(s.irq_warning == 1 && s.irq_passive == 1 && s.irq_bus_off == 0 && s.tx_ok == 0);
    CHECK(!bxcan_tx_idle(&na.can));
    CHECK(bxcan_poll(&na.can) == CL_OK);
}

static void test_error_interrupts_come_back(void) {
    fresh_start();
    node_start(&na);
    for (unsigned round = 1; round <= 3U; round++) {
        bxcan_model_set_counters(&na.hw, 100, 5);
        CHECK(serve(&na) == 1U);
        CHECK(bxcan_poll(&na.can) == CL_OK); /* still high: must not switch on again */
        CHECK(serve(&na) == 0U);
        CHECK(bxcan_get_stats(&na.can).irq_warning == round);
        bxcan_model_set_counters(&na.hw, 95, 5);
        CHECK(bxcan_poll(&na.can) == CL_OK);
    }
    const bxcan_errors_t e = bxcan_errors(&na.can);
    CHECK(e.tec == 95 && e.rec == 5 && !e.warning);
}

static cl_status_t poll_at(node_t *n, uint32_t ms) {
    clock_ms = ms;
    return bxcan_poll(&n->can);
}

static void test_bus_off_and_recovery(void) {
    fresh_start();
    node_prepare(&na);
    na.cfg.recover_wait_ms = 50;
    REQUIRE(bxcan_init(&na.can, &na.cfg) == CL_OK);
    for (unsigned i = 0; i < 5U; i++) {
        CHECK(send_id(&na, 0x100U + i, 0) == CL_OK);
    }
    bxcan_model_set_counters(&na.hw, 256, 0);
    CHECK(serve(&na) < 10U);
    CHECK(bxcan_get_stats(&na.can).irq_bus_off == 1);
    CHECK(send_id(&na, 0x200, 0) == CL_ERR_BUS_OFF); /* also before the first poll */
    CHECK(bxcan_recover(&na.can) == CL_ERR_STATE);
    CHECK(poll_at(&na, 2000) == CL_ERR_BUS_OFF);
    (void)serve(&na);
    CHECK(bxcan_tx_idle(&na.can)); /* old frames are gone */
    CHECK(bxcan_get_stats(&na.can).tx_discarded == 5);

    /* Nothing happens by itself: this configuration wants to be asked. */
    bxcan_model_quiet(&na.hw, 1000);
    CHECK(poll_at(&na, 5000) == CL_ERR_BUS_OFF);
    CHECK(bxcan_errors(&na.can).bus_off);

    CHECK(bxcan_recover(&na.can) == CL_OK);
    CHECK(poll_at(&na, 5001) == CL_AGAIN); /* the pause of 50 ms was over long ago */
    for (uint32_t t = 0; t < 10U && na.can.state != BXCAN_REC_LISTEN; t++) {
        CHECK(poll_at(&na, 5002U + t) == CL_AGAIN);
    }
    CHECK((na.hw.reg[0] & BXCAN_MCR_INRQ) == 0U); /* it listens again */
    for (uint32_t t = 0; t < 10U; t++) {
        CHECK(poll_at(&na, 5020U + t) == CL_AGAIN);
    }
    bxcan_model_quiet(&na.hw, 127);
    CHECK(poll_at(&na, 5100) == CL_AGAIN);
    CHECK(send_id(&na, 0x200, 0) == CL_ERR_BUS_OFF);
    bxcan_model_quiet(&na.hw, 1);
    CHECK(poll_at(&na, 5101) == CL_OK);
    CHECK(bxcan_get_stats(&na.can).recoveries == 1);
    CHECK(send_id(&na, 0x200, 0) == CL_OK);
    CHECK(send_one(&na).id == 0x200);

    /* A second time: the interrupt was switched on again. */
    (void)poll_at(&na, 5200);
    bxcan_model_set_counters(&na.hw, 256, 0);
    CHECK(serve(&na) < 10U);
    CHECK(bxcan_get_stats(&na.can).irq_bus_off == 2);
}

static void test_auto_recovery_waits(void) {
    fresh_start();
    node_prepare(&na);
    na.cfg.auto_recover = true;
    na.cfg.recover_wait_ms = 100;
    REQUIRE(bxcan_init(&na.can, &na.cfg) == CL_OK);
    bxcan_model_set_counters(&na.hw, 256, 0);
    (void)serve(&na);
    CHECK(poll_at(&na, 2000) == CL_ERR_BUS_OFF);
    CHECK(poll_at(&na, 2099) == CL_ERR_BUS_OFF);
    CHECK(poll_at(&na, 2100) == CL_AGAIN);
    /* The controller does not answer: go back, pause, ask again. */
    na.hw.mode_left = 1000;
    CHECK(poll_at(&na, 2105) == CL_AGAIN);
    CHECK(poll_at(&na, 2110) == CL_ERR_BUS_OFF);
    CHECK(poll_at(&na, 2150) == CL_ERR_BUS_OFF);
    CHECK(poll_at(&na, 2210) == CL_AGAIN);
}

/* RM0390 30.7.6: entering and leaving init mode starts the recovery, and bus-off ends only after
 * 128 x 11 recessive bits. bxcan_init does enter and leave init mode. So after it the driver must
 * wait for the rest, not see a new bus-off and wait for bxcan_recover(). */
static void test_init_during_bus_off(void) {
    fresh_start();
    node_start(&na); /* auto_recover is off */
    bxcan_model_set_counters(&na.hw, 256, 0);
    (void)serve(&na);
    CHECK(bxcan_poll(&na.can) == CL_ERR_BUS_OFF);
    REQUIRE(bxcan_init(&na.can, &na.cfg) == CL_OK);
    CHECK(bxcan_errors(&na.can).bus_off);
    CHECK(send_id(&na, 0x200, 0) == CL_ERR_BUS_OFF);
    CHECK(bxcan_poll(&na.can) == CL_AGAIN);
    bxcan_model_quiet(&na.hw, 127);
    CHECK(bxcan_poll(&na.can) == CL_AGAIN);
    bxcan_model_quiet(&na.hw, 1);
    CHECK(bxcan_poll(&na.can) == CL_OK);
    CHECK(bxcan_get_stats(&na.can).recoveries == 1);
    CHECK(send_id(&na, 0x200, 0) == CL_OK);
    CHECK(send_one(&na).id == 0x200);
}

/* ---- everything at once ----
 *
 * After every single register access of the driver, the hardware may finish a frame, a frame may
 * arrive, and a waiting interrupt runs, unless the driver holds interrupts off. This is where a
 * missing critical section shows. */

#define SOAK_IDS 6U

typedef struct {
    uint32_t rng;
    bool in_irq;
    int on_wire;
    uint8_t next_out[SOAK_IDS]; /* per identifier: the number expected next */
    unsigned out_total;
    unsigned wrong_order;
    uint8_t rx_sent;
} soak_t;

static uint32_t rnd(soak_t *s) {
    s->rng ^= s->rng << 13U;
    s->rng ^= s->rng >> 17U;
    s->rng ^= s->rng << 5U;
    return s->rng;
}

static void soak_wire(soak_t *s) {
    if (s->on_wire < 0) {
        s->on_wire = bxcan_model_tx_start(&na.hw);
        return;
    }
    const bool ok = rnd(s) % 8U != 0U;
    if (ok) {
        can_frame_t f;
        bxcan_model_box_frame(&na.hw, s->on_wire, &f);
        const unsigned k = (unsigned)(f.id / 0x100U) % SOAK_IDS;
        s->wrong_order += (f.data[0] != s->next_out[k]) ? 1U : 0U;
        s->next_out[k]++;
        s->out_total++;
    }
    bxcan_model_tx_end(&na.hw, s->on_wire, ok);
    s->on_wire = -1;
}

static void soak_hook(void *ctx, bool irq_ok) {
    soak_t *s = ctx;
    if (rnd(s) % 6U == 0U) {
        soak_wire(s);
    }
    if (rnd(s) % 40U == 0U) {
        const can_frame_t f = frame(0x321, 0, 1, s->rx_sent);
        s->rx_sent++;
        (void)bxcan_model_rx(&na.hw, &f);
    }
    if (irq_ok && !s->in_irq) {
        s->in_irq = true;
        CHECK(serve(&na) < 100U);
        s->in_irq = false;
    }
}

static void test_soak_interrupts_everywhere(void) {
    unsigned requeued = 0;
    unsigned received = 0;
    for (uint32_t seed = 1; seed <= 40U; seed++) {
        fresh_start();
        node_start(&na);
        soak_t s;
        memset(&s, 0, sizeof(s));
        s.rng = seed * 2654435761U;
        s.on_wire = -1;
        uint8_t next_in[SOAK_IDS] = {0};
        unsigned accepted = 0;
        uint32_t arrivals = 0;
        bxcan_model_set_hook(soak_hook, &s);
        for (unsigned i = 0; i < 400U; i++) {
            const uint32_t k = rnd(&s) % SOAK_IDS;
            const cl_status_t st = send_id(&na, k * 0x100U + 1U, next_in[k]);
            CHECK(st == CL_OK || st == CL_ERR_BUSY);
            if (st == CL_OK) {
                next_in[k]++;
                accepted++;
            }
            can_frame_t f;
            if (bxcan_recv(&na.can, &f) == CL_OK) {
                arrivals++;
            }
        }
        for (unsigned i = 0; i < 2000U && !bxcan_tx_idle(&na.can); i++) {
            (void)bxcan_errors(&na.can);
        }
        CHECK(bxcan_tx_idle(&na.can));
        bxcan_model_set_hook(NULL, NULL);
        (void)serve(&na);
        can_frame_t f;
        while (bxcan_recv(&na.can, &f) == CL_OK) {
            arrivals++;
        }
        const bxcan_stats_t st = bxcan_get_stats(&na.can);
        CHECK(s.out_total == accepted); /* nothing lost, nothing sent twice */
        CHECK(st.tx_ok == accepted);
        CHECK(s.wrong_order == 0);
        CHECK(st.rx_frames == arrivals);
        CHECK(na.hw.violations == 0);
        requeued += st.tx_requeued;
        received += arrivals;
    }
    CHECK(requeued > 100U); /* the interesting path really ran */
    CHECK(received > 100U);
}

/* ---- ISO-TP over two controllers ---- */

typedef struct {
    isotp_t tp;
    bxcan_isotp_t link;
    uint8_t buf[4096];
    unsigned others;
} endpoint_t;

static endpoint_t ea;
static endpoint_t eb;

static void count_other(void *ctx, const can_frame_t *f) {
    (void)f;
    (*(unsigned *)ctx)++;
}

static void endpoint_start(endpoint_t *e, node_t *n, uint32_t tx, uint32_t rx, uint8_t bs) {
    memset(e, 0, sizeof(*e));
    node_start(n);
    const isotp_cfg_t c = {.tx_id = tx,
                           .rx_id = rx,
                           .frame_len = 8,
                           .block_size = bs,
                           .pad_byte = 0xCC,
                           .timeout_ms = 100};
    CHECK(isotp_init(&e->tp, &c, e->buf, sizeof(e->buf)) == CL_OK);
    CHECK(bxcan_isotp_init(&e->link, &n->can, &e->tp, count_other, &e->others) == CL_OK);
}

/* One millisecond: about four frames at 500 kbit/s. */
static void run_ms(unsigned ms, bool connected) {
    bxcan_model_t *const both[2] = {&na.hw, &nb.hw};
    for (unsigned t = 0; t < ms; t++) {
        clock_ms++;
        (void)bxcan_poll(&na.can);
        (void)bxcan_isotp_poll(&ea.link, clock_ms);
        (void)bxcan_poll(&nb.can);
        (void)bxcan_isotp_poll(&eb.link, clock_ms);
        for (unsigned i = 0; i < 4U; i++) {
            can_frame_t f;
            bool acked;
            (void)bxcan_model_bus(both, connected ? 2U : 1U, &f, &acked);
            (void)serve(&na);
            (void)serve(&nb);
        }
    }
}

static void test_isotp_over_driver(void) {
    static const size_t sizes[] = {1, 7, 8, 62, 500, 4095};
    static uint8_t msg[4095];
    for (size_t i = 0; i < sizeof(msg); i++) {
        msg[i] = (uint8_t)(i * 7U + (i >> 8U));
    }
    for (uint8_t bs = 0; bs <= 8U; bs = (uint8_t)(bs + 4U)) {
        fresh_start();
        endpoint_start(&ea, &na, 0x7E0, 0x7E8, bs);
        endpoint_start(&eb, &nb, 0x7E8, 0x7E0, bs);
        for (size_t k = 0; k < sizeof(sizes) / sizeof(sizes[0]); k++) {
            CHECK(isotp_send(&ea.tp, msg, sizes[k], clock_ms) == CL_OK);
            const uint8_t *got = NULL;
            size_t len = 0;
            for (unsigned t = 0; t < 1000U && isotp_rx_take(&eb.tp, &got, &len) != CL_OK; t++) {
                run_ms(1, true);
            }
            REQUIRE(got != NULL);
            CHECK(len == sizes[k] && memcmp(got, msg, len) == 0);
            isotp_rx_release(&eb.tp);
            run_ms(3, true);
            CHECK(isotp_tx_state(&ea.tp) == ISOTP_TX_IDLE && isotp_tx_result(&ea.tp) == CL_OK);
            CHECK(bxcan_tx_idle(&na.can));
        }
        CHECK(send_id(&na, 0x123, 0) == CL_OK);
        run_ms(2, true);
        CHECK(eb.others == 1 && ea.others == 0);
        CHECK(na.hw.violations == 0 && nb.hw.violations == 0);
    }
}

/* Length code 15 on every frame of a message (Zephyr issue 122931). Each still carries 8 bytes,
 * so nothing may be written past them in the receive buffer. 19 bytes: the last frame is not
 * full, so a copy that ignores the message length reaches the guard. */
static void test_isotp_length_code_15(void) {
    fresh_start();
    node_start(&na);
    static isotp_t tp;
    static uint8_t buf[31];
    memset(buf, 0xEE, sizeof(buf));
    const isotp_cfg_t c = {.tx_id = 0x7E8, .rx_id = 0x7E0, .frame_len = 8};
    REQUIRE(isotp_init(&tp, &c, buf, 19) == CL_OK); /* the last 12 bytes are a guard */
    bxcan_isotp_t link;
    REQUIRE(bxcan_isotp_init(&link, &na.can, &tp, NULL, NULL) == CL_OK);
    for (unsigned k = 0; k < 3U; k++) { /* FF with 6 bytes, then two CFs with 7 */
        can_frame_t f = frame(0x7E0, 0, 8, (uint8_t)(8U * k));
        f.data[0] = (uint8_t)((k == 0U) ? 0x10U : 0x20U + k);
        if (k == 0U) {
            f.data[1] = 19;
        }
        f.len = 15;
        REQUIRE(bxcan_model_rx(&na.hw, &f));
        (void)serve(&na);
        CHECK(bxcan_isotp_poll(&link, clock_ms) == CL_OK);
    }
    const uint8_t *got;
    size_t n;
    REQUIRE(isotp_rx_take(&tp, &got, &n) == CL_OK);
    CHECK(n == 19 && got[0] == 2 && got[5] == 7 && got[6] == 9 && got[18] == 22);
    for (unsigned i = 19; i < sizeof(buf); i++) {
        CHECK(buf[i] == 0xEE);
    }
}

/* The cable is pulled. ISO-TP gives up, and the frame that still waits in a mailbox must be thrown
 * away before the cable comes back. */
static void test_isotp_unplugged(void) {
    static const uint8_t msg[20] = {1, 2, 3};
    fresh_start();
    endpoint_start(&ea, &na, 0x7E0, 0x7E8, 0);
    endpoint_start(&eb, &nb, 0x7E8, 0x7E0, 0);
    CHECK(isotp_send(&ea.tp, msg, sizeof(msg), clock_ms) == CL_OK);
    run_ms(150, false);
    CHECK(isotp_tx_state(&ea.tp) == ISOTP_TX_IDLE && isotp_tx_result(&ea.tp) == CL_ERR_TIMEOUT);
    CHECK(!bxcan_tx_idle(&na.can));
    CHECK(bxcan_errors(&na.can).passive);
    bxcan_tx_flush(&na.can);
    (void)serve(&na);
    CHECK(bxcan_tx_idle(&na.can));
    CHECK(isotp_send(&ea.tp, msg, sizeof(msg), clock_ms) == CL_OK);
    run_ms(20, true);
    const uint8_t *got = NULL;
    size_t len = 0;
    CHECK(isotp_rx_take(&eb.tp, &got, &len) == CL_OK && len == sizeof(msg));
}

/* STmin is a promise to the receiver about the bus: from the end of one consecutive frame to the
 * start of the next. More urgent traffic of other nodes holds our frames back here, and the
 * frames must not come out bunched together afterwards. One step is a quarter millisecond, one
 * frame on the wire. */
static void test_isotp_stmin_on_the_wire(void) {
    static const uint8_t msg[200] = {1, 2, 3};
    for (uint8_t stmin = 1; stmin <= 3U; stmin++) {
        for (unsigned burst = 0; burst <= 24U; burst++) {
            fresh_start();
            endpoint_start(&ea, &na, 0x7E0, 0x7E8, 0);
            endpoint_start(&eb, &nb, 0x7E8, 0x7E0, 0);
            eb.tp.cfg.stmin = stmin;
            CHECK(isotp_send(&ea.tp, msg, sizeof(msg), clock_ms) == CL_OK);
            bxcan_model_t *const both[2] = {&na.hw, &nb.hw};
            unsigned last_cf = 0;
            unsigned cfs = 0;
            unsigned too_close = 0;
            for (unsigned step = 1; step < 2000U; step++) {
                clock_ms += (step % 4U == 0U) ? 1U : 0U;
                (void)bxcan_isotp_poll(&ea.link, clock_ms);
                (void)bxcan_isotp_poll(&eb.link, clock_ms);
                if (step % 29U < burst) {
                    continue; /* another node has the bus */
                }
                can_frame_t f;
                bool acked;
                if (bxcan_model_bus(both, 2, &f, &acked) == 0 && (f.data[0] >> 4U) == 2U) {
                    /* It takes this whole step, so the gap is the full steps in between. */
                    too_close += (cfs > 0U && step - last_cf - 1U < 4U * stmin) ? 1U : 0U;
                    last_cf = step;
                    cfs++;
                }
                (void)serve(&na);
                (void)serve(&nb);
            }
            CHECK(cfs == 28U);
            CHECK(too_close == 0U);
            const uint8_t *got = NULL;
            size_t len = 0;
            CHECK(isotp_rx_take(&eb.tp, &got, &len) == CL_OK && len == sizeof(msg));
        }
    }
}

/* ---- starting again ---- */

typedef struct {
    bool active;
    bool first_seen;
    bool first_was_locked;
    unsigned irq_on_cleared; /* an interrupt could have run on a half cleared driver */
    int on_wire;
    unsigned countdown;
} restart_t;

static void restart_hook(void *ctx, bool irq_ok) {
    restart_t *w = ctx;
    if (!w->active) {
        return;
    }
    if (!w->first_seen) {
        w->first_seen = true;
        w->first_was_locked = !irq_ok;
    }
    if (irq_ok && na.can.state == BXCAN_OFF && bxcan_model_irq_lines(&na.hw) != 0U) {
        w->irq_on_cleared++;
    }
    if (w->on_wire >= 0 && --w->countdown == 0U) { /* the frame on the wire ends meanwhile */
        bxcan_model_tx_end(&na.hw, w->on_wire, true);
        w->on_wire = -1;
    }
}

static void test_init_again_drops_old_frames(void) {
    for (int with_wire = 0; with_wire <= 1; with_wire++) {
        fresh_start();
        node_start(&na);
        CHECK(send_id(&na, 0x100, 0) == CL_OK);
        (void)send_one(&na);
        for (unsigned i = 0; i < 5U; i++) {
            CHECK(send_id(&na, 0x200U + i, 0) == CL_OK);
        }
        /* A frame waits in the FIFO, so the receive interrupt is pending. */
        const can_frame_t f = frame(0x321, 0, 1, 0);
        CHECK(bxcan_model_rx(&na.hw, &f));
        restart_t w = {.active = true, .on_wire = -1, .countdown = 12};
        if (with_wire == 1) {
            w.on_wire = bxcan_model_tx_start(&na.hw);
        }
        bxcan_model_set_hook(restart_hook, &w);
        clock_step = 1;
        const bxcan_cfg_t *own = &na.can.cfg; /* the natural thing to pass */
        CHECK(bxcan_init(&na.can, own) == CL_OK);
        w.active = false;
        CHECK(w.first_was_locked);
        CHECK(w.irq_on_cleared == 0U);
        CHECK(bxcan_model_next_box(&na.hw) == -1); /* nothing old may go out */
        (void)serve(&na);
        CHECK(bxcan_tx_idle(&na.can));
        CHECK(bxcan_get_stats(&na.can).tx_ok == 0);
        CHECK(send_id(&na, 0x300, 0) == CL_OK);
        CHECK(send_one(&na).id == 0x300);
        CHECK(na.hw.violations == 0);
    }
}

/* A mailbox that never becomes empty must end in an error, not in a hang. */
static void test_init_again_with_a_stuck_mailbox(void) {
    fresh_start();
    node_start(&na);
    CHECK(send_id(&na, 0x100, 0) == CL_OK);
    (void)bxcan_model_tx_start(&na.hw);
    clock_step = 1;
    const bxcan_cfg_t cfg = na.cfg;
    CHECK(bxcan_init(&na.can, &cfg) == CL_ERR_TIMEOUT);
    CHECK(send_id(&na, 0x100, 0) == CL_ERR_STATE);
}

/* ---- edges ---- */

/* A second opinion on the calculator. It walks the register fields, not the number of quanta,
 * and tries every prescaler instead of working one out. */
typedef struct {
    bool usable;
    uint32_t miss; /* best sample point distance for this many quanta */
} quanta_t;

static void timing_oracle_case(uint32_t pclk, uint32_t rate, uint32_t want_sp, uint32_t tol,
                               const quanta_t *table, unsigned *accepted) {
    uint64_t best_ppm = UINT64_MAX;
    uint32_t best_miss = 0;
    uint32_t best_q = 0;
    for (uint32_t brp = 1; brp <= 1024U; brp++) {
        for (uint32_t q = 8; q <= 25U; q++) {
            if (!table[q].usable) {
                continue;
            }
            const uint64_t ticks = (uint64_t)rate * brp * q;
            const uint64_t off = (ticks > pclk) ? (ticks - pclk) : (pclk - ticks);
            if (off * 1000000U > tol * ticks) {
                continue;
            }
            const uint64_t ppm = (off * 1000000U + ticks - 1U) / ticks;
            const bool better =
                ppm < best_ppm || (ppm == best_ppm && (table[q].miss < best_miss ||
                                                       (table[q].miss == best_miss && q > best_q)));
            if (better) {
                best_ppm = ppm;
                best_miss = table[q].miss;
                best_q = q;
            }
        }
    }
    bxcan_timing_t t;
    const cl_status_t st = bxcan_timing_calc(pclk, rate, (uint16_t)want_sp, tol, &t);
    CHECK((st == CL_OK) == (best_q != 0U));
    if (st != CL_OK || best_q == 0U) {
        return;
    }
    (*accepted)++;
    const uint32_t q = 1U + t.ts1 + t.ts2;
    const uint32_t sp = ((1U + t.ts1) * 1000U + q / 2U) / q;
    const uint32_t miss = (sp > want_sp) ? (sp - want_sp) : (want_sp - sp);
    const uint64_t ticks = (uint64_t)rate * t.prescaler * q;
    const uint64_t off = (ticks > pclk) ? (ticks - pclk) : (pclk - ticks);
    CHECK(t.error_ppm == best_ppm && (off * 1000000U + ticks - 1U) / ticks == best_ppm);
    CHECK(q == best_q && miss == best_miss && sp == t.sample_permille);
}

static void test_timing_many_clocks_and_rates(void) {
    static const uint32_t clocks[] = {1000000,   4000000,   7372800,   8000000,  11059200, 12000000,
                                      14745600,  16000000,  24000000,  25000000, 30000000, 32000000,
                                      36000000,  40000000,  42000000,  45000000, 48000000, 50000000,
                                      54000000,  60000000,  72000000,  80000000, 84000000, 90000000,
                                      100000000, 120000000, 168000000, 180000000};
    static const uint32_t named[] = {5000,   10000,  20000,  33333,  47619,  50000,
                                     83333,  95238,  100000, 125000, 250000, 307692,
                                     500000, 615384, 666666, 800000, 888888, 1000000};
    static const uint32_t points[] = {750, 875};
    static const uint32_t tolerances[] = {0, 1000, 5000, 20000};
    const size_t nnamed = sizeof(named) / sizeof(named[0]);
    unsigned cases = 0;
    unsigned accepted = 0;
    for (size_t p = 0; p < 2U; p++) {
        quanta_t table[26] = {{false, 0}};
        for (uint32_t ts1 = 1; ts1 <= 16U; ts1++) {
            for (uint32_t ts2 = 2; ts2 <= 8U; ts2++) {
                const uint32_t q = 1U + ts1 + ts2;
                if (q < 8U || q > 25U) {
                    continue;
                }
                const uint32_t sp = ((1U + ts1) * 1000U + q / 2U) / q;
                const uint32_t miss = (sp > points[p]) ? (sp - points[p]) : (points[p] - sp);
                if (miss <= 50U && (!table[q].usable || miss < table[q].miss)) {
                    table[q].usable = true;
                    table[q].miss = miss;
                }
            }
        }
        for (size_t c = 0; c < sizeof(clocks) / sizeof(clocks[0]); c++) {
            /* the named rates, then a stride across the whole range */
            for (size_t r = 0; r < nnamed + 126U; r++) {
                const uint32_t rate =
                    (r < nnamed) ? named[r] : (uint32_t)(5000U + (r - nnamed) * 7919U);
                timing_oracle_case(clocks[c], rate, points[p], tolerances[(c + r) % 4U], table,
                                   &accepted);
                cases++;
            }
        }
    }
    CHECK(cases == 8064U);
    CHECK(accepted > 1000U && accepted < cases); /* both answers really happen */
}

static void test_init_refuses_every_bad_field(void) {
    fresh_start();
    node_prepare(&na);
    for (unsigned k = 0; k < 17U; k++) {
        bxcan_cfg_t c = na.cfg;
        switch (k) {
        case 0:
            c.regs = NULL;
            break;
        case 1:
            c.filter_regs = NULL;
            break;
        case 2:
            c.filters = NULL;
            break;
        case 3:
            c.rx_buf = NULL;
            break;
        case 4:
            c.tx_buf = NULL;
            break;
        case 5:
            c.now_ms = NULL;
            break;
        case 6:
            c.nfilters = 15;
            break; /* a controller has 14 banks */
        case 7:
            c.first_bank = 7;
            break;
        case 8:
            c.rx_cap = 0;
            break;
        case 9:
            c.tx_cap = 0;
            break;
        case 10:
            c.timeout_ms = 1;
            break;
        case 11:
            c.max_spins = 0;
            break;
        case 12:
            c.timing.prescaler = 0;
            break;
        case 13:
            c.timing.prescaler = 1025;
            break;
        case 14:
            c.timing.ts1 = 17;
            break;
        case 15:
            c.timing.ts2 = 9;
            break;
        default:
            c.timing.sjw = 0;
            break;
        }
        CHECK(bxcan_init(&na.can, &c) == CL_ERR_ARG);
    }
    static const bxcan_filter_t bad[] = {
        {.kind = BXCAN_FILTER_PAIR, .id_a = 1, .mask_or_id_b = 0x800},
        {.kind = BXCAN_FILTER_MASK, .id_a = 1, .mask_or_id_b = 0x800},
        {.kind = BXCAN_FILTER_MASK, .flags = CAN_FLAG_EXT, .id_a = 0x20000000},
        {.kind = BXCAN_FILTER_PAIR, .flags = CAN_FLAG_FD, .id_a = 1, .mask_or_id_b = 1},
        {.kind = (bxcan_filter_kind_t)3},
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        bxcan_cfg_t c = na.cfg;
        c.filters = &bad[i];
        CHECK(bxcan_init(&na.can, &c) == CL_ERR_ARG);
    }
    /* A refused configuration touches no register. */
    CHECK(na.hw.violations == 0);
    CHECK(na.hw.reg[offsetof(bxcan_regs_t, FA1R) / 4U] == 0U);
    CHECK((na.hw.reg[0] & BXCAN_MCR_SLEEP) != 0U);
}

static void test_all_filter_banks(void) {
    bxcan_filter_t set[14];
    memset(set, 0, sizeof(set));
    for (uint32_t i = 0; i < 14U; i++) {
        set[i].kind = BXCAN_FILTER_PAIR;
        set[i].id_a = 0x100U + i;
        set[i].mask_or_id_b = 0x100U + i;
    }
    for (uint8_t first = 0; first <= 14U; first = (uint8_t)(first + 14U)) {
        fresh_start();
        node_prepare(&na);
        na.cfg.filters = set;
        na.cfg.nfilters = 14;
        na.cfg.first_bank = first;
        REQUIRE(bxcan_init(&na.can, &na.cfg) == CL_OK);
        CHECK(na.hw.violations == 0);
        CHECK(na.hw.reg[offsetof(bxcan_regs_t, FA1R) / 4U] == (0x3FFFU << first));
        if (first == 0U) { /* the fake controller receives through CAN1's banks only */
            for (uint32_t i = 0; i < 14U; i++) {
                CHECK(hears(&na, 0x100U + i, 0));
            }
            CHECK(!hears(&na, 0x10E, 0));
            /* Starting again with fewer filters must switch the other banks off. */
            na.cfg.nfilters = 1;
            REQUIRE(bxcan_init(&na.can, &na.cfg) == CL_OK);
            CHECK(hears(&na, 0x100, 0));
            CHECK(!hears(&na, 0x10D, 0));
        }
    }
}

/* Counts stay exact over several overflows, also when the ring indexes wrap at 2^32. */
static void test_rx_counts_over_many_overflows(void) {
    fresh_start();
    node_start(&na);
    atomic_store(&na.can.rx.head, UINT32_MAX - 2U);
    atomic_store(&na.can.rx.tail, UINT32_MAX - 2U);
    for (unsigned round = 1; round <= 3U; round++) {
        for (uint8_t i = 0; i < RX_CAP + 5U; i++) {
            const can_frame_t f = frame(0x100, 0, 1, i);
            (void)bxcan_model_rx(&na.hw, &f);
            (void)serve(&na);
        }
        can_frame_t got;
        for (uint8_t i = 0; i < RX_CAP; i++) {
            REQUIRE(bxcan_recv(&na.can, &got) == CL_OK);
            CHECK(got.data[0] == i);
        }
        CHECK(bxcan_recv(&na.can, &got) == CL_AGAIN);
        /* Now the interrupt is late: ten frames into a FIFO of three. */
        for (uint8_t i = 0; i < 10U; i++) {
            const can_frame_t f = frame(0x100, 0, 1, i);
            (void)bxcan_model_rx(&na.hw, &f);
        }
        (void)serve(&na);
        while (bxcan_recv(&na.can, &got) == CL_OK) {
        }
        const bxcan_stats_t s = bxcan_get_stats(&na.can);
        CHECK(s.rx_ring_full == 5U * round);
        CHECK(s.rx_overruns == round); /* one per event, not one per lost frame */
        CHECK(s.rx_frames == (RX_CAP + 3U) * round);
    }
}

/* All 720 orders of six frames, on an idle bus or with the first one already on the wire. What
 * comes out is sorted by identifier, apart from the frame that had already started. */
static void test_tx_every_order(void) {
    unsigned wrong = 0;
    for (unsigned on_wire = 0; on_wire <= 1U; on_wire++) {
        for (unsigned perm = 0; perm < 720U; perm++) {
            uint32_t left[6] = {0, 1, 2, 3, 4, 5};
            uint32_t order[6];
            unsigned code = perm;
            for (unsigned n = 6; n > 0U; n--) {
                const unsigned pick = code % n;
                code /= n;
                order[6U - n] = left[pick];
                for (unsigned i = pick; i + 1U < n; i++) {
                    left[i] = left[i + 1U];
                }
            }
            fresh_start();
            node_start(&na);
            int box = -1;
            for (unsigned i = 0; i < 6U; i++) {
                wrong += (send_id(&na, 0x100U + order[i], 0) != CL_OK) ? 1U : 0U;
                (void)serve(&na);
                if (i == 0U && on_wire == 1U) {
                    box = bxcan_model_tx_start(&na.hw);
                }
            }
            uint32_t expect = 0x100;
            if (box >= 0) {
                bxcan_model_tx_end(&na.hw, box, true);
                (void)serve(&na);
            }
            for (unsigned i = on_wire; i < 6U; i++) {
                if (on_wire == 1U && expect == 0x100U + order[0]) {
                    expect++;
                }
                wrong += (send_one(&na).id != expect) ? 1U : 0U;
                expect++;
            }
            wrong += bxcan_tx_idle(&na.can) ? 0U : 1U;
            wrong += (bxcan_get_stats(&na.can).tx_ok != 6U) ? 1U : 0U;
            wrong += na.hw.violations;
        }
    }
    CHECK(wrong == 0U);
}

/* A full queue refuses even the most urgent frame, and then nothing is aborted for it. */
static void test_tx_full_queue_refuses_urgent(void) {
    fresh_start();
    node_prepare(&na);
    na.cfg.tx_cap = 3;
    REQUIRE(bxcan_init(&na.can, &na.cfg) == CL_OK);
    for (uint32_t id = 0x700; id < 0x703U; id++) {
        CHECK(send_id(&na, id, 0) == CL_OK);
    }
    CHECK(send_id(&na, 0x001, 0) == CL_ERR_BUSY);
    CHECK(!na.hw.abort_asked[0] && !na.hw.abort_asked[1] && !na.hw.abort_asked[2]);
    CHECK(send_one(&na).id == 0x700);
    CHECK(send_id(&na, 0x001, 0) == CL_OK);
    CHECK(send_one(&na).id == 0x001);
    CHECK(bxcan_get_stats(&na.can).tx_requeued == 0);
}

/* Flush while a frame is on the wire and then fails: it is discarded once and never sent. A new
 * frame with the same identifier waits for the mailbox to be reported free. */
static void test_tx_flush_on_the_wire(void) {
    fresh_start();
    node_start(&na);
    CHECK(send_id(&na, 0x100, 1) == CL_OK);
    const int box = bxcan_model_tx_start(&na.hw);
    bxcan_tx_flush(&na.can);
    CHECK(send_id(&na, 0x100, 2) == CL_OK);
    CHECK(bxcan_model_next_box(&na.hw) == box);
    bxcan_model_tx_end(&na.hw, box, false);
    (void)serve(&na);
    CHECK(send_one(&na).data[0] == 2);
    CHECK(bxcan_tx_idle(&na.can));
    const bxcan_stats_t s = bxcan_get_stats(&na.can);
    CHECK(s.tx_discarded == 1 && s.tx_ok == 1 && s.tx_requeued == 0);
}

/* ---- ISO-TP and bus-off ---- */

/* The sender goes bus-off in the middle of a message. It must not report success. */
static void test_isotp_bus_off_mid_message(void) {
    static uint8_t msg[500];
    memset(msg, 0x5A, sizeof(msg));
    fresh_start();
    endpoint_start(&ea, &na, 0x7E0, 0x7E8, 0);
    endpoint_start(&eb, &nb, 0x7E8, 0x7E0, 0);
    CHECK(isotp_send(&ea.tp, msg, sizeof(msg), clock_ms) == CL_OK);
    run_ms(5, true);
    REQUIRE(isotp_tx_state(&ea.tp) == ISOTP_TX_SEND_CF);
    bxcan_model_set_counters(&na.hw, 256, 0);
    (void)serve(&na);
    run_ms(150, true);
    CHECK(isotp_tx_state(&ea.tp) == ISOTP_TX_IDLE);
    CHECK(isotp_tx_result(&ea.tp) == CL_ERR_BUS_OFF);
    const uint8_t *got = NULL;
    size_t len = 0;
    CHECK(isotp_rx_take(&eb.tp, &got, &len) == CL_AGAIN);
    CHECK(isotp_rx_error(&eb.tp) == CL_ERR_TIMEOUT);

    /* After recovery the next message goes through whole. */
    CHECK(bxcan_recover(&na.can) == CL_OK);
    run_ms(10, true);
    bxcan_model_quiet(&na.hw, 128);
    run_ms(2, true);
    CHECK(isotp_send(&ea.tp, msg, sizeof(msg), clock_ms) == CL_OK);
    run_ms(100, true);
    CHECK(isotp_tx_result(&ea.tp) == CL_OK);
    CHECK(isotp_rx_take(&eb.tp, &got, &len) == CL_OK && len == sizeof(msg));
}

/* Bus-off while waiting for flow control: no reason to wait for the timeout. */
static void test_isotp_bus_off_waiting_for_flow_control(void) {
    static const uint8_t msg[20] = {1, 2, 3};
    fresh_start();
    endpoint_start(&ea, &na, 0x7E0, 0x7E8, 0);
    CHECK(isotp_send(&ea.tp, msg, sizeof(msg), clock_ms) == CL_OK);
    CHECK(bxcan_isotp_poll(&ea.link, clock_ms) == CL_OK);
    REQUIRE(isotp_tx_state(&ea.tp) == ISOTP_TX_WAIT_FC);
    bxcan_model_set_counters(&na.hw, 256, 0);
    (void)serve(&na);
    (void)bxcan_poll(&na.can);
    CHECK(bxcan_isotp_poll(&ea.link, clock_ms) == CL_ERR_BUS_OFF);
    CHECK(isotp_tx_state(&ea.tp) == ISOTP_TX_IDLE);
    CHECK(isotp_tx_result(&ea.tp) == CL_ERR_BUS_OFF);
}

/* A frame that the driver had no room for yet is dropped by bus-off. ISO-TP already counted it
 * as sent, so the result has to be taken back. */
static void test_isotp_bus_off_with_a_frame_waiting(void) {
    static const uint8_t msg[5] = {1, 2, 3, 4, 5};
    fresh_start();
    endpoint_start(&ea, &na, 0x7E0, 0x7E8, 0);
    for (uint32_t i = 0; i < TX_CAP; i++) {
        CHECK(send_id(&na, 0x100U + i, 0) == CL_OK);
    }
    CHECK(isotp_send(&ea.tp, msg, sizeof(msg), clock_ms) == CL_OK);
    CHECK(bxcan_isotp_poll(&ea.link, clock_ms) == CL_OK);
    REQUIRE(ea.link.has_waiting);
    bxcan_model_set_counters(&na.hw, 256, 0);
    (void)serve(&na);
    (void)bxcan_poll(&na.can);
    CHECK(bxcan_isotp_poll(&ea.link, clock_ms) == CL_ERR_BUS_OFF);
    CHECK(isotp_tx_result(&ea.tp) == CL_ERR_BUS_OFF);
    CHECK(!ea.link.has_waiting);
}

/* ---- when is a send done? ----
 *
 * isotp_tx_result() may say CL_OK only when every frame of the message was acknowledged. */

/* Bus-off, recovery, back on the bus, all seen by bxcan_poll only. ISO-TP is not polled. */
static void bus_off_and_back(node_t *n) {
    bxcan_model_set_counters(&n->hw, 256, 0);
    (void)serve(n);
    CHECK(bxcan_poll(&n->can) == CL_ERR_BUS_OFF);
    (void)serve(n);
    CHECK(bxcan_recover(&n->can) == CL_OK);
    for (unsigned i = 0; i < 20U; i++) {
        clock_ms++;
        CHECK(bxcan_poll(&n->can) == CL_AGAIN);
    }
    bxcan_model_quiet(&n->hw, 128);
    CHECK(bxcan_poll(&n->can) == CL_OK);
}

static void both_endpoints(void) {
    fresh_start();
    endpoint_start(&ea, &na, 0x7E0, 0x7E8, 0);
    endpoint_start(&eb, &nb, 0x7E8, 0x7E0, 0);
}

static bool send_ended(cl_status_t want) {
    return isotp_tx_state(&ea.tp) == ISOTP_TX_IDLE && isotp_tx_result(&ea.tp) == want;
}

/* A new message goes through whole. */
static void next_message_works(void) {
    static uint8_t msg[300];
    memset(msg, 0x33, sizeof(msg));
    isotp_rx_release(&eb.tp);
    CHECK(isotp_send(&ea.tp, msg, sizeof(msg), clock_ms) == CL_OK);
    run_ms(50, true);
    CHECK(send_ended(CL_OK));
    const uint8_t *got = NULL;
    size_t len = 0;
    REQUIRE(isotp_rx_take(&eb.tp, &got, &len) == CL_OK);
    CHECK(len == sizeof(msg) && memcmp(got, msg, len) == 0);
}

/* A queued frame is not a sent frame, also after it was pulled out of its mailbox. */
static void test_isotp_done_means_acknowledged(void) {
    static const uint8_t msg[5] = {1, 2, 3, 4, 5};
    both_endpoints();
    CHECK(isotp_send(&ea.tp, msg, sizeof(msg), clock_ms) == CL_OK);
    CHECK(bxcan_isotp_poll(&ea.link, clock_ms) == CL_OK);
    CHECK(isotp_tx_state(&ea.tp) != ISOTP_TX_IDLE);
    CHECK(isotp_tx_result(&ea.tp) == CL_AGAIN);
    CHECK(isotp_send(&ea.tp, msg, sizeof(msg), clock_ms) == CL_ERR_BUSY);
    for (uint32_t id = 0x100; id < 0x103U; id++) {
        CHECK(send_id(&na, id, 0) == CL_OK);
    }
    (void)serve(&na);
    CHECK(bxcan_get_stats(&na.can).tx_requeued == 1);
    for (uint32_t id = 0x100; id < 0x103U; id++) {
        CHECK(send_one(&na).id == id);
        CHECK(bxcan_isotp_poll(&ea.link, clock_ms) == CL_OK);
        CHECK(isotp_tx_state(&ea.tp) != ISOTP_TX_IDLE);
    }
    CHECK(send_one(&na).id == 0x7E0);
    CHECK(bxcan_isotp_poll(&ea.link, clock_ms) == CL_OK);
    CHECK(send_ended(CL_OK));
}

static void test_isotp_bus_off_after_the_last_frame_is_queued(void) {
    static const uint8_t msg[62] = {1, 2, 3};
    static const size_t sizes[] = {5, 62}; /* one frame; first frame and 8 more */
    for (size_t k = 0; k < 2U; k++) {
        both_endpoints();
        CHECK(isotp_send(&ea.tp, msg, sizes[k], clock_ms) == CL_OK);
        if (k == 0U) {
            CHECK(bxcan_isotp_poll(&ea.link, clock_ms) == CL_OK);
        } else {
            run_ms(3, true);
        }
        REQUIRE(ea.tp.tx_pos == sizes[k]); /* all handed over */
        REQUIRE(bxcan_tx_has(&na.can, 0x7E0, 0));
        bxcan_model_set_counters(&na.hw, 256, 0);
        (void)serve(&na);
        (void)bxcan_poll(&na.can);
        CHECK(bxcan_isotp_poll(&ea.link, clock_ms) == CL_ERR_BUS_OFF);
        CHECK(send_ended(CL_ERR_BUS_OFF));
    }
}

/* The other way round: everything was acknowledged, then bus-off. That is a success. */
static void test_isotp_bus_off_after_the_acknowledge(void) {
    static const uint8_t msg[5] = {1, 2, 3, 4, 5};
    both_endpoints();
    CHECK(isotp_send(&ea.tp, msg, sizeof(msg), clock_ms) == CL_OK);
    CHECK(bxcan_isotp_poll(&ea.link, clock_ms) == CL_OK);
    CHECK(send_one(&na).id == 0x7E0);
    bxcan_model_set_counters(&na.hw, 256, 0);
    (void)serve(&na);
    (void)bxcan_isotp_poll(&ea.link, clock_ms);
    CHECK(send_ended(CL_OK));
}

/* Bus-off begins and ends between two calls of bxcan_isotp_poll. */
static void test_isotp_bus_off_between_two_polls(void) {
    static uint8_t msg[500];
    memset(msg, 0x5A, sizeof(msg));
    for (unsigned stage = 0; stage < 3U; stage++) {
        both_endpoints();
        CHECK(isotp_send(&ea.tp, msg, (stage == 0U) ? 5U : sizeof(msg), clock_ms) == CL_OK);
        if (stage == 2U) {
            run_ms(5, true); /* in the middle of the consecutive frames */
            REQUIRE(isotp_tx_state(&ea.tp) == ISOTP_TX_SEND_CF);
        } else {
            CHECK(bxcan_isotp_poll(&ea.link, clock_ms) == CL_OK);
        }
        if (stage == 1U) {
            CHECK(send_one(&na).id == 0x7E0); /* nothing queued, waiting for flow control */
            REQUIRE(isotp_tx_state(&ea.tp) == ISOTP_TX_WAIT_FC);
        }
        bus_off_and_back(&na);
        (void)bxcan_isotp_poll(&ea.link, clock_ms);
        CHECK(send_ended(CL_ERR_BUS_OFF));
        run_ms(5, true);
        next_message_works();
    }
}

/* bxcan_tx_flush by the application makes the same hole in a message as bus-off. */
static void test_isotp_flush_ends_the_send(void) {
    static uint8_t msg[500];
    memset(msg, 0x5A, sizeof(msg));
    both_endpoints();
    CHECK(isotp_send(&ea.tp, msg, sizeof(msg), clock_ms) == CL_OK);
    run_ms(5, true);
    REQUIRE(bxcan_tx_has(&na.can, 0x7E0, 0));
    bxcan_tx_flush(&na.can);
    (void)serve(&na);
    run_ms(1, true);
    CHECK(send_ended(CL_ERR_NO_ACK));
    next_message_works();

    /* The frame was on the wire and got through all the same. The driver cannot promise that
     * for a whole message, so the answer stays on the safe side. */
    both_endpoints();
    CHECK(isotp_send(&ea.tp, msg, 5, clock_ms) == CL_OK);
    CHECK(bxcan_isotp_poll(&ea.link, clock_ms) == CL_OK);
    const int box = bxcan_model_tx_start(&na.hw);
    bxcan_tx_flush(&na.can);
    bxcan_model_tx_end(&na.hw, box, true);
    (void)serve(&na);
    CHECK(bxcan_get_stats(&na.can).tx_ok == 1);
    CHECK(bxcan_isotp_poll(&ea.link, clock_ms) == CL_OK);
    CHECK(send_ended(CL_ERR_NO_ACK));
}

/* Give up, flush, isotp_init, send again, with no poll in between. The new message must not be
 * blamed for the flush, and a frame of the old one must not go out. */
static void test_isotp_start_over_after_a_flush(void) {
    static const uint8_t old_msg[5] = {1, 2, 3, 4, 5};
    for (uint32_t full = 0; full <= 1U; full++) {
        both_endpoints();
        for (uint32_t i = 0; i < full * TX_CAP; i++) {
            CHECK(send_id(&na, 0x100U + i, 0) == CL_OK);
        }
        CHECK(isotp_send(&ea.tp, old_msg, sizeof(old_msg), clock_ms) == CL_OK);
        CHECK(bxcan_isotp_poll(&ea.link, clock_ms) == CL_OK);
        CHECK(ea.link.has_waiting == (full == 1U));
        bxcan_tx_flush(&na.can);
        (void)serve(&na);
        const isotp_cfg_t c = ea.tp.cfg;
        CHECK(isotp_init(&ea.tp, &c, ea.buf, sizeof(ea.buf)) == CL_OK);
        next_message_works();
    }
}

/* bxcan_init in the middle of a message drops its frames too. */
static void test_isotp_driver_restart_ends_the_send(void) {
    static uint8_t msg[500];
    memset(msg, 0x5A, sizeof(msg));
    both_endpoints();
    CHECK(isotp_send(&ea.tp, msg, sizeof(msg), clock_ms) == CL_OK);
    run_ms(5, true);
    REQUIRE(isotp_tx_state(&ea.tp) == ISOTP_TX_SEND_CF);
    CHECK(bxcan_init(&na.can, &na.cfg) == CL_OK);
    (void)bxcan_isotp_poll(&ea.link, clock_ms);
    CHECK(send_ended(CL_ERR_NO_ACK));
    next_message_works();
}

/* Nobody acknowledges. "Done when acknowledged" must not turn into "never done". */
static void test_isotp_send_ends_when_nobody_answers(void) {
    static uint8_t msg[500];
    memset(msg, 0x5A, sizeof(msg));
    static const size_t sizes[] = {5, 20};
    for (uint32_t full = 0; full <= 1U; full++) { /* 1: the driver has no room for our frame */
        for (size_t k = 0; k < 2U; k++) {
            both_endpoints();
            for (uint32_t i = 0; i < full * TX_CAP; i++) {
                CHECK(send_id(&na, 0x100U + i, 0) == CL_OK);
            }
            CHECK(isotp_send(&ea.tp, msg, sizes[k], clock_ms) == CL_OK);
            run_ms(90, false);
            CHECK(isotp_tx_state(&ea.tp) != ISOTP_TX_IDLE);
            run_ms(30, false);
            CHECK(send_ended(CL_ERR_TIMEOUT));
            bxcan_tx_flush(&na.can);
            (void)serve(&na);
            next_message_works();
        }
    }
    /* The cable is pulled in the middle of the consecutive frames. */
    both_endpoints();
    CHECK(isotp_send(&ea.tp, msg, sizeof(msg), clock_ms) == CL_OK);
    run_ms(5, true);
    REQUIRE(isotp_tx_state(&ea.tp) == ISOTP_TX_SEND_CF);
    run_ms(120, false);
    CHECK(send_ended(CL_ERR_TIMEOUT));
}

/* A slow bus is not a dead bus: the limit is for one step, not for the whole queue. */
static void test_isotp_slow_bus_does_not_time_out(void) {
    static const uint8_t msg[62] = {1, 2, 3};
    both_endpoints();
    CHECK(isotp_send(&ea.tp, msg, sizeof(msg), clock_ms) == CL_OK);
    run_ms(3, true);
    REQUIRE(ea.tp.tx_pos == sizeof(msg) && bxcan_tx_has(&na.can, 0x7E0, 0));
    bxcan_model_t *const both[2] = {&na.hw, &nb.hw};
    const uint32_t start = clock_ms;
    while (bxcan_tx_has(&na.can, 0x7E0, 0) && clock_ms - start < 2000U) {
        clock_ms += 60; /* the limit is 100 */
        can_frame_t f;
        bool acked;
        CHECK(bxcan_model_bus(both, 2, &f, &acked) == 0);
        (void)serve(&na);
        (void)serve(&nb);
        (void)bxcan_isotp_poll(&ea.link, clock_ms);
        (void)bxcan_isotp_poll(&eb.link, clock_ms);
    }
    CHECK(clock_ms - start > 200U);
    CHECK(send_ended(CL_OK));
    const uint8_t *got = NULL;
    size_t len = 0;
    CHECK(isotp_rx_take(&eb.tp, &got, &len) == CL_OK && len == sizeof(msg));
}

/* A flow control for an incoming message has no room in the driver, and no frame gets out. The
 * send and the receive must both end by timeout. */
static void test_isotp_blocked_flow_control_times_out(void) {
    static const uint8_t msg[20] = {1, 2, 3};
    can_frame_t first = frame(0x7E8, 0, 8, 0);
    first.data[0] = 0x10;
    first.data[1] = 20;
    can_frame_t go_on = frame(0x7E8, 0, 8, 0);
    memset(go_on.data, 0, sizeof(go_on.data));
    go_on.data[0] = 0x30;
    for (unsigned stage = 0; stage < 3U; stage++) {
        both_endpoints();
        if (stage > 0U) {
            CHECK(isotp_send(&ea.tp, msg, sizeof(msg), clock_ms) == CL_OK);
            CHECK(bxcan_isotp_poll(&ea.link, clock_ms) == CL_OK);
        }
        if (stage == 2U) {
            CHECK(send_one(&na).id == 0x7E0); /* our first frame got out */
            CHECK(bxcan_model_rx(&na.hw, &go_on));
        }
        uint32_t id = 0x100;
        while (send_id(&na, id, 0) == CL_OK) {
            id++;
        }
        CHECK(bxcan_model_rx(&na.hw, &first));
        (void)serve(&na);
        CHECK(bxcan_isotp_poll(&ea.link, clock_ms) == CL_OK);
        REQUIRE(ea.link.has_waiting && ea.link.waiting.data[0] == 0x30U);
        if (stage == 0U) {
            CHECK(isotp_send(&ea.tp, msg, sizeof(msg), clock_ms) == CL_OK);
        }
        run_ms(90, false);
        CHECK(isotp_tx_state(&ea.tp) != ISOTP_TX_IDLE);
        CHECK(isotp_rx_state(&ea.tp) == ISOTP_RX_WAIT_CF);
        run_ms(30, false);
        CHECK(send_ended(CL_ERR_TIMEOUT));
        CHECK(isotp_rx_state(&ea.tp) == ISOTP_RX_IDLE);
        CHECK(isotp_rx_error(&ea.tp) == CL_ERR_TIMEOUT);
        CHECK(!ea.link.has_waiting);
        bxcan_tx_flush(&na.can);
        (void)serve(&na);
        next_message_works();
    }
}

/* A flush that finds nothing to throw away does no harm to a send. */
static void test_isotp_empty_flush_is_harmless(void) {
    static const uint8_t msg[62] = {1, 2, 3};
    for (unsigned stage = 0; stage < 2U; stage++) {
        both_endpoints();
        eb.tp.cfg.stmin = 5;
        CHECK(isotp_send(&ea.tp, msg, sizeof(msg), clock_ms) == CL_OK);
        const isotp_tx_state_t want = (stage == 0U) ? ISOTP_TX_WAIT_FC : ISOTP_TX_SEND_CF;
        for (unsigned i = 0; i < 10U && isotp_tx_state(&ea.tp) != want; i++) {
            run_ms(1, true);
        }
        REQUIRE(isotp_tx_state(&ea.tp) == want && bxcan_tx_idle(&na.can));
        bxcan_tx_flush(&na.can);
        run_ms(100, true);
        CHECK(send_ended(CL_OK));
        const uint8_t *got = NULL;
        size_t len = 0;
        CHECK(isotp_rx_take(&eb.tp, &got, &len) == CL_OK && len == sizeof(msg));
    }
}

static void feed_nb(uint8_t pci, uint8_t second, uint8_t fill) {
    can_frame_t f = frame(0x7E0, 0, 8, 0);
    memset(f.data, fill, sizeof(f.data));
    f.data[0] = pci;
    f.data[1] = second;
    (void)bxcan_model_rx(&nb.hw, &f);
}

/* The flow control waits for room in the driver. Meanwhile its reception ends. */
static void test_isotp_waiting_go_on_is_dropped(void) {
    both_endpoints();
    for (uint32_t i = 0; i < TX_CAP; i++) {
        CHECK(send_id(&nb, 0x100U + i, 0) == CL_OK);
    }
    feed_nb(0x10, 100, 0xAA);
    (void)serve(&nb);
    CHECK(bxcan_isotp_poll(&eb.link, clock_ms) == CL_OK);
    REQUIRE(eb.link.has_waiting);
    feed_nb(0x03, 0xBB, 0xBB); /* a single frame takes the place of the long message */
    (void)serve(&nb);
    unsigned flow_controls = 0;
    for (unsigned i = 0; i < TX_CAP + 4U; i++) {
        flow_controls += (send_one(&nb).id == 0x7E8U) ? 1U : 0U;
        CHECK(bxcan_isotp_poll(&eb.link, clock_ms) == CL_OK);
    }
    CHECK(flow_controls == 0U);
    CHECK(isotp_rx_state(&eb.tp) == ISOTP_RX_READY);
}

/* There is room for it again, but too late: the time for its reception is up. */
static void test_isotp_late_go_on_is_dropped(void) {
    both_endpoints();
    for (uint32_t i = 0; i < TX_CAP; i++) {
        CHECK(send_id(&nb, 0x100U + i, 0) == CL_OK);
    }
    feed_nb(0x10, 100, 0xAA);
    (void)serve(&nb);
    CHECK(bxcan_isotp_poll(&eb.link, clock_ms) == CL_OK);
    REQUIRE(eb.link.has_waiting);
    CHECK(send_one(&nb).id == 0x100U);
    clock_ms += eb.tp.cfg.timeout_ms + 1U;
    CHECK(bxcan_isotp_poll(&eb.link, clock_ms) == CL_OK);
    CHECK(isotp_rx_error(&eb.tp) == CL_ERR_TIMEOUT);
    CHECK(!bxcan_tx_has(&nb.can, 0x7E8, 0));
}

/* An answer "no room" that could not get out for too long. The other side has given up, and might
 * take it as the answer to its next message. */
static void test_isotp_late_overflow_answer_is_dropped(void) {
    both_endpoints();
    for (uint32_t i = 0; i < TX_CAP; i++) {
        CHECK(send_id(&nb, 0x100U + i, 0) == CL_OK);
    }
    feed_nb(0x03, 0xAA, 0xAA); /* a message that nobody takes */
    feed_nb(0x10, 100, 0xBB);
    (void)serve(&nb);
    CHECK(bxcan_isotp_poll(&eb.link, clock_ms) == CL_OK);
    REQUIRE(eb.link.has_waiting && eb.link.waiting.data[0] == 0x32U);
    CHECK(bxcan_isotp_poll(&eb.link, clock_ms) == CL_OK);
    clock_ms += eb.tp.cfg.timeout_ms + 1U;
    CHECK(bxcan_isotp_poll(&eb.link, clock_ms) == CL_OK);
    CHECK(!eb.link.has_waiting);
}

/* A flow control goes before a pause. But if its reception has ended, it is thrown away, and then
 * the next frame of our own message must still keep the pause (STmin) that the other side asked
 * for. The reception ends in the same poll (0), or its time is up while our frame waits for room
 * in the driver (1). */
static void test_isotp_dropped_go_on_keeps_the_pause(void) {
    static const uint8_t msg[50] = {1, 2, 3};
    for (unsigned how = 0; how < 2U; how++) {
        both_endpoints();
        CHECK(isotp_send(&eb.tp, msg, sizeof(msg), clock_ms) == CL_OK);
        CHECK(bxcan_isotp_poll(&eb.link, clock_ms) == CL_OK);
        CHECK(send_one(&nb).data[0] == 0x10U);
        feed_nb(0x30, 0, 5); /* go on, 5 ms between frames */
        (void)serve(&nb);
        for (uint32_t i = 0; how == 1U && i < TX_CAP; i++) {
            CHECK(send_id(&nb, 0x100U + i, 0) == CL_OK);
        }
        CHECK(bxcan_isotp_poll(&eb.link, clock_ms) == CL_OK);
        REQUIRE(eb.tp.tx_pos == 13U && eb.link.has_waiting == (how == 1U));
        clock_ms += 20;
        feed_nb(0x10, 20, 0xAA);
        if (how == 0U) {
            feed_nb(0x01, 0xBB, 0xBB);
        } else {
            (void)serve(&nb);
            CHECK(bxcan_isotp_poll(&eb.link, clock_ms) == CL_OK);
            CHECK(send_one(&nb).id == 0x100U); /* now there is room */
            clock_ms += eb.tp.cfg.timeout_ms + 1U;
        }
        (void)serve(&nb);
        CHECK(bxcan_isotp_poll(&eb.link, clock_ms) == CL_OK);
        CHECK(eb.tp.tx_pos == 13U); /* the second frame was not handed out */
        can_frame_t f = send_one(&nb);
        while (f.id < 0x7E8U) {
            f = send_one(&nb);
        }
        CHECK(f.id == 0x7E8U && f.data[0] == 0x21U);
        for (unsigned ms = 0; ms <= 5U; ms++) {
            CHECK(bxcan_isotp_poll(&eb.link, clock_ms) == CL_OK);
            CHECK(bxcan_tx_idle(&nb.can));
            clock_ms++;
        }
        CHECK(bxcan_isotp_poll(&eb.link, clock_ms) == CL_OK);
        CHECK(send_one(&nb).data[0] == 0x22U);
    }
}

/* The receiver has 118 of 125 bytes. The sender gives up and starts another message, whose first
 * frame the receiver loses. The next frame has the sequence number that was due. ISO-TP cannot
 * tell, but the driver knows that something is missing. */
static void test_isotp_lost_frame_ends_the_reception(void) {
    for (unsigned how = 0; how < 5U; how++) {
        both_endpoints();
        feed_nb(0x10, 125, 0xAA);
        for (unsigned k = 1; k <= 16U; k++) {
            (void)serve(&nb);
            CHECK(bxcan_isotp_poll(&eb.link, clock_ms) == CL_OK);
            feed_nb((uint8_t)(0x20U + k % 16U), 0xAA, 0xAA);
        }
        (void)serve(&nb);
        CHECK(bxcan_isotp_poll(&eb.link, clock_ms) == CL_OK);
        CHECK(send_one(&nb).id == 0x7E8);
        REQUIRE(isotp_rx_state(&eb.tp) == ISOTP_RX_WAIT_CF);

        const can_frame_t other = frame(0x111, 0, 1, 0);
        if (how == 0U) { /* the ring is full */
            for (unsigned i = 0; i < RX_CAP; i++) {
                (void)bxcan_model_rx(&nb.hw, &other);
                (void)serve(&nb);
            }
            feed_nb(0x10, 125, 0xBB);
            (void)serve(&nb);
            CHECK(bxcan_get_stats(&nb.can).rx_ring_full == 1);
            CHECK(bxcan_isotp_poll(&eb.link, clock_ms) == CL_OK);
        } else if (how == 1U) { /* the FIFO is full: a later frame replaces ours */
            for (unsigned i = 0; i < 3U; i++) {
                (void)bxcan_model_rx(&nb.hw, &other);
            }
            feed_nb(0x10, 125, 0xBB);
            (void)bxcan_model_rx(&nb.hw, &other);
            (void)serve(&nb);
            CHECK(bxcan_get_stats(&nb.can).rx_overruns == 1);
        } else if (how == 2U) { /* a restart empties the ring */
            feed_nb(0x10, 125, 0xBB);
            (void)serve(&nb);
            CHECK(bxcan_init(&nb.can, &nb.cfg) == CL_OK);
        } else if (how == 3U) { /* off the bus, and another node acknowledges */
            bus_off_and_back(&nb);
        } else { /* the same, but bxcan_poll has not seen yet that we are back */
            bxcan_model_set_counters(&nb.hw, 256, 0);
            (void)serve(&nb);
            CHECK(bxcan_poll(&nb.can) == CL_ERR_BUS_OFF);
            CHECK(bxcan_recover(&nb.can) == CL_OK);
            for (unsigned i = 0; i < 20U; i++) {
                CHECK(bxcan_poll(&nb.can) == CL_AGAIN);
            }
            bxcan_model_quiet(&nb.hw, 128);
        }
        feed_nb(0x21, 0xBB, 0xBB);
        (void)serve(&nb);
        CHECK(bxcan_isotp_poll(&eb.link, clock_ms) == ((how == 4U) ? CL_ERR_BUS_OFF : CL_OK));
        const uint8_t *got = NULL;
        size_t len = 0;
        CHECK(isotp_rx_take(&eb.tp, &got, &len) == CL_AGAIN);
        CHECK(isotp_rx_error(&eb.tp) == CL_ERR_SEQ);
        CHECK(bxcan_poll(&nb.can) == CL_OK);
        next_message_works();
    }
}

/* The same hole, but the frames in front of it were not looked at either when it happened. So it
 * is not enough to notice that something was lost: it matters where. */
static void test_isotp_lost_frame_behind_unread_ones(void) {
    const can_frame_t other = frame(0x111, 0, 1, 0);
    for (unsigned how = 0; how < 3U; how++) {
        both_endpoints();
        feed_nb(0x10, 20, 0xAA);
        feed_nb(0x21, 0xAA, 0xAA);
        if (how == 0U) { /* 2 + 6 frames fill the ring, then three are lost */
            (void)serve(&nb);
            for (unsigned i = 2; i < RX_CAP; i++) {
                (void)bxcan_model_rx(&nb.hw, &other);
                (void)serve(&nb);
            }
            feed_nb(0x22, 0xAA, 0xAA);
            (void)serve(&nb);
            CHECK(bxcan_get_stats(&nb.can).rx_ring_full == 1);
            CHECK(bxcan_isotp_poll(&eb.link, clock_ms) == CL_OK);
        } else if (how == 1U) { /* the FIFO keeps the first two and the newest */
            feed_nb(0x22, 0xAA, 0xAA);
            feed_nb(0x10, 125, 0xBB);
            feed_nb(0x21, 0xBB, 0xBB);
        } else { /* a restart keeps the FIFO, but hears nothing for a while */
            CHECK(bxcan_init(&nb.can, &nb.cfg) == CL_OK);
        }
        feed_nb(0x22, 0xBB, 0xBB);
        (void)serve(&nb);
        CHECK(bxcan_isotp_poll(&eb.link, clock_ms) == CL_OK);
        const uint8_t *got = NULL;
        size_t len = 0;
        CHECK(isotp_rx_take(&eb.tp, &got, &len) == CL_AGAIN);
        CHECK(isotp_rx_error(&eb.tp) == CL_ERR_SEQ);
        next_message_works();
    }
}

/* Random faults at any register access: frames that fail, bus-off, recovery, flushes. ISO-TP is
 * polled six times less often than the driver, so some bus-offs come and go unseen. The test
 * counts acknowledged frames on the wire by itself and compares when a send claims CL_OK. */
typedef struct {
    soak_t s;
    uint8_t tag;    /* every payload byte of the current message */
    unsigned acked; /* frames of the current message that got through */
    bool fc_due;
} fault_soak_t;

static void fault_wire(fault_soak_t *k) {
    soak_t *s = &k->s;
    if (s->on_wire < 0) {
        if (bxcan_model_on_bus(&na.hw)) {
            s->on_wire = bxcan_model_tx_start(&na.hw);
        }
        return;
    }
    const bool bus_off = rnd(s) % 60U == 0U;
    const bool ok = !bus_off && rnd(s) % 8U != 0U;
    if (ok) {
        can_frame_t f;
        bxcan_model_box_frame(&na.hw, s->on_wire, &f);
        const bool first_frame = (f.data[0] >> 4U) == 1U;
        if (f.data[first_frame ? 2 : 1] == k->tag) {
            k->acked++;
            k->fc_due = k->fc_due || first_frame;
        }
    }
    bxcan_model_tx_end(&na.hw, s->on_wire, ok);
    s->on_wire = -1;
    if (bus_off) {
        bxcan_model_set_counters(&na.hw, 256, 0);
    }
}

static void fault_hook(void *ctx, bool irq_ok) {
    fault_soak_t *k = ctx;
    if (rnd(&k->s) % 6U == 0U) {
        fault_wire(k);
    }
    if (k->fc_due && rnd(&k->s) % 4U == 0U) {
        k->fc_due = false;
        can_frame_t fc = frame(0x7E8, 0, 8, 0);
        memset(fc.data, 0, sizeof(fc.data));
        fc.data[0] = 0x30; /* go on, no block size, no pause */
        (void)bxcan_model_rx(&na.hw, &fc);
    }
    if (rnd(&k->s) % 10U == 0U) {
        bxcan_model_quiet(&na.hw, 128);
    }
    if (irq_ok && !k->s.in_irq) {
        k->s.in_irq = true;
        CHECK(serve(&na) < 100U);
        k->s.in_irq = false;
    }
}

static void test_isotp_ok_only_if_all_frames_got_through(void) {
    static uint8_t msg[62];
    unsigned good = 0;
    unsigned failed = 0;
    unsigned wrong = 0;
    unsigned unseen = 0; /* bus-offs that no bxcan_isotp_poll saw */
    for (uint32_t seed = 1; seed <= 20U; seed++) {
        fresh_start();
        endpoint_start(&ea, &na, 0x7E0, 0x7E8, 0);
        na.can.cfg.auto_recover = true;
        fault_soak_t k;
        memset(&k, 0, sizeof(k));
        k.s.rng = seed * 2654435761U;
        k.s.on_wire = -1;
        unsigned need = 0;
        bool saw_off = false;
        uint32_t recoveries = 0;
        bxcan_model_set_hook(fault_hook, &k);
        for (unsigned i = 0; i < 6000U; i++) {
            clock_ms++;
            if (rnd(&k.s) % 200U == 0U) {
                bxcan_tx_flush(&na.can);
            }
            (void)bxcan_poll(&na.can);
            if (bxcan_get_stats(&na.can).recoveries != recoveries) {
                recoveries++;
                unseen += saw_off ? 0U : 1U;
                saw_off = false;
            }
            if (rnd(&k.s) % 6U == 0U) {
                saw_off = bxcan_isotp_poll(&ea.link, clock_ms) == CL_ERR_BUS_OFF || saw_off;
            }
            if (isotp_tx_state(&ea.tp) != ISOTP_TX_IDLE) {
                continue;
            }
            if (need != 0U) {
                const bool ok = isotp_tx_result(&ea.tp) == CL_OK;
                good += ok ? 1U : 0U;
                failed += ok ? 0U : 1U;
                wrong += (ok && k.acked != need) ? 1U : 0U;
            }
            const size_t len = (rnd(&k.s) % 2U == 0U) ? 5U : sizeof(msg);
            need = (len == 5U) ? 1U : 9U;
            k.tag++;
            k.acked = 0;
            k.fc_due = false;
            memset(msg, k.tag, sizeof(msg));
            CHECK(isotp_send(&ea.tp, msg, len, clock_ms) == CL_OK);
        }
        bxcan_model_set_hook(NULL, NULL);
        CHECK(na.hw.violations == 0);
    }
    printf("  fault soak: %u sends ok, %u failed, %u wrongly ok, %u bus-offs unseen by ISO-TP\n",
           good, failed, wrong, unseen);
    CHECK(wrong == 0U);
    CHECK(good > 100U && failed > 100U && unseen > 10U); /* the interesting paths really ran */
}

/* ---- receive budget (docs/BXCAN.md, "How long may the main loop stay away?") ---- */

/* Start of frame to start of the next: 44 bits of the shortest frame and 3 of intermission. */
#define SHORTEST_PERIOD 47U

static void test_shortest_frame_is_44_bits(void) {
    static can_bits_t bits;
    size_t data = CAN_BITS_MAX;
    size_t remote = CAN_BITS_MAX;
    for (uint32_t id = 0; id <= CAN_ID_STD_MASK; id++) {
        can_frame_t f = frame(id, 0, 0, 0);
        REQUIRE(can_encode_bits(&f, true, &bits) == CL_OK);
        data = (bits.n < data) ? bits.n : data;
        /* A remote frame carries no data, but its length code may still be 0 to 8. */
        for (uint8_t len = 0; len <= 8U; len++) {
            f.flags = CAN_FLAG_RTR;
            f.len = len;
            REQUIRE(can_encode_bits(&f, true, &bits) == CL_OK);
            remote = (bits.n < remote) ? bits.n : remote;
        }
    }
    CHECK(data == 45U);   /* seven zeros in a row without data: always one stuff bit */
    CHECK(remote == 44U); /* some remote frame needs no stuff bit at all */
}

/* Frames end at bit times 1, 48, 95, ... and the main loop empties the ring at time 0 and
 * again at time `away`. The interrupt is served at once. Returns the frames that were lost. */
static uint32_t lost_while_away(uint32_t cap, uint32_t away) {
    static bxcan_msg_t ring[64];
    fresh_start();
    node_prepare(&na);
    na.cfg.rx_buf = ring;
    na.cfg.rx_cap = cap;
    CHECK(bxcan_init(&na.can, &na.cfg) == CL_OK);
    const can_frame_t f = frame(0x555, 0, 0, 0);
    for (uint32_t end = 1; end < away; end += SHORTEST_PERIOD) {
        (void)bxcan_model_rx(&na.hw, &f);
        (void)serve(&na);
    }
    const bxcan_stats_t s = bxcan_get_stats(&na.can);
    CHECK(s.rx_overruns == 0U); /* the FIFO does not help or hurt here */
    return s.rx_ring_full;
}

static void test_rx_budget_of_the_main_loop(void) {
    static const uint32_t caps[] = {8, 16, 32, 64};
    for (size_t i = 0; i < sizeof(caps) / sizeof(caps[0]); i++) {
        const uint32_t budget = caps[i] * SHORTEST_PERIOD; /* bit times */
        CHECK(lost_while_away(caps[i], budget) == 0U);
        CHECK(lost_while_away(caps[i], budget + 2U) == 1U);
    }
    /* The table in the docs, in microseconds. */
    static const uint32_t rate[] = {125000, 250000, 500000, 1000000};
    static const uint32_t loop32_us[] = {12032, 6016, 3008, 1504};
    static const uint32_t irq_us[] = {1128, 564, 282, 141};
    for (size_t i = 0; i < 4U; i++) {
        CHECK(UINT64_C(1000000) * 32U * SHORTEST_PERIOD / rate[i] == loop32_us[i]);
        CHECK(UINT64_C(1000000) * 3U * SHORTEST_PERIOD / rate[i] == irq_us[i]);
    }
}

/* The interrupt is held off. Three more frames fit in the FIFO, the fourth overruns it. */
static void test_rx_budget_of_the_interrupt(void) {
    fresh_start();
    node_start(&na);
    const can_frame_t f = frame(0x555, 0, 0, 0);
    for (unsigned i = 0; i < 3U; i++) {
        (void)bxcan_model_rx(&na.hw, &f);
    }
    (void)serve(&na);
    CHECK(bxcan_get_stats(&na.can).rx_overruns == 0U);
    CHECK(bxcan_get_stats(&na.can).rx_frames == 3U);
    for (unsigned i = 0; i < 4U; i++) {
        (void)bxcan_model_rx(&na.hw, &f);
    }
    (void)serve(&na);
    CHECK(bxcan_get_stats(&na.can).rx_overruns == 1U);
    CHECK(bxcan_get_stats(&na.can).rx_frames == 6U);
}

void run_bxcan_tests(void) {
    RUN(test_timing_known_values);
    RUN(test_timing_refuses);
    RUN(test_timing_against_every_setting);
    RUN(test_init_registers);
    RUN(test_init_timeouts);
    RUN(test_init_refuses_bad_config);
    RUN(test_filters);
    RUN(test_filters_of_can2);
    RUN(test_rx_contents);
    RUN(test_rx_order_and_slow_release);
    RUN(test_rx_fifo_overrun_is_counted);
    RUN(test_rx_overrun_during_handler_is_not_lost);
    RUN(test_rx_ring_full);
    RUN(test_tx_contents);
    RUN(test_tx_refuses);
    RUN(test_tx_urgent_frame_overtakes);
    RUN(test_tx_less_urgent_frame_does_not_abort);
    RUN(test_tx_abort_loses_the_race);
    RUN(test_tx_same_id_keeps_order);
    RUN(test_tx_priority_across_formats);
    RUN(test_tx_flush);
    RUN(test_lone_node);
    RUN(test_error_interrupts_come_back);
    RUN(test_bus_off_and_recovery);
    RUN(test_auto_recovery_waits);
    RUN(test_init_during_bus_off);
    RUN(test_soak_interrupts_everywhere);
    RUN(test_isotp_over_driver);
    RUN(test_isotp_length_code_15);
    RUN(test_isotp_unplugged);
    RUN(test_isotp_stmin_on_the_wire);
    RUN(test_init_again_drops_old_frames);
    RUN(test_init_again_with_a_stuck_mailbox);
    RUN(test_timing_many_clocks_and_rates);
    RUN(test_init_refuses_every_bad_field);
    RUN(test_all_filter_banks);
    RUN(test_rx_counts_over_many_overflows);
    RUN(test_tx_every_order);
    RUN(test_tx_full_queue_refuses_urgent);
    RUN(test_tx_flush_on_the_wire);
    RUN(test_isotp_bus_off_mid_message);
    RUN(test_isotp_bus_off_waiting_for_flow_control);
    RUN(test_isotp_bus_off_with_a_frame_waiting);
    RUN(test_isotp_done_means_acknowledged);
    RUN(test_isotp_bus_off_after_the_last_frame_is_queued);
    RUN(test_isotp_bus_off_after_the_acknowledge);
    RUN(test_isotp_bus_off_between_two_polls);
    RUN(test_isotp_flush_ends_the_send);
    RUN(test_isotp_start_over_after_a_flush);
    RUN(test_isotp_driver_restart_ends_the_send);
    RUN(test_isotp_send_ends_when_nobody_answers);
    RUN(test_isotp_slow_bus_does_not_time_out);
    RUN(test_isotp_blocked_flow_control_times_out);
    RUN(test_isotp_empty_flush_is_harmless);
    RUN(test_isotp_waiting_go_on_is_dropped);
    RUN(test_isotp_late_go_on_is_dropped);
    RUN(test_isotp_late_overflow_answer_is_dropped);
    RUN(test_isotp_dropped_go_on_keeps_the_pause);
    RUN(test_isotp_lost_frame_ends_the_reception);
    RUN(test_isotp_lost_frame_behind_unread_ones);
    RUN(test_isotp_ok_only_if_all_frames_got_through);
    RUN(test_shortest_frame_is_44_bits);
    RUN(test_rx_budget_of_the_main_loop);
    RUN(test_rx_budget_of_the_interrupt);
}
