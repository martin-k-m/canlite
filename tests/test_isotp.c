#include <stdlib.h>
#include <string.h>

#include "canlite/can_bus.h"
#include "canlite/isotp.h"
#include "minitest.h"
#include "tests.h"

#define MSG_MAX 4096U
#define LOG_MAX 700U

static isotp_cfg_t cfg_for(uint32_t tx, uint32_t rx, uint8_t frame_len) {
    isotp_cfg_t c;
    memset(&c, 0, sizeof(c));
    c.tx_id = tx;
    c.rx_id = rx;
    c.frame_len = frame_len;
    c.pad_byte = 0xCC;
    c.timeout_ms = 100;
    c.max_wait = 3;
    return c;
}

static void make_msg(uint8_t *m, size_t n, uint8_t seed) {
    for (size_t i = 0; i < n; i++) {
        m[i] = (uint8_t)(seed + i * 7U + (i >> 8U));
    }
}

typedef struct {
    isotp_t a;
    isotp_t b;
    uint8_t abuf[MSG_MAX];
    uint8_t bbuf[MSG_MAX];
    uint32_t now;
    can_frame_t log[LOG_MAX];
    uint32_t log_ms[LOG_MAX];
    unsigned nlog;
} pair_t;

static void pair_init(pair_t *p, uint8_t frame_len, uint8_t bs, uint8_t stmin) {
    memset(p, 0, sizeof(*p));
    isotp_cfg_t ca = cfg_for(0x7E0, 0x7E8, frame_len);
    isotp_cfg_t cb = cfg_for(0x7E8, 0x7E0, frame_len);
    cb.block_size = bs; /* b is the receiver in most tests: it dictates BS and STmin */
    cb.stmin = stmin;
    ca.block_size = bs;
    ca.stmin = stmin;
    CHECK(isotp_init(&p->a, &ca, p->abuf, sizeof(p->abuf)) == CL_OK);
    CHECK(isotp_init(&p->b, &cb, p->bbuf, sizeof(p->bbuf)) == CL_OK);
}

/* Move frames between the two endpoints, one millisecond at a time. */
static void pump(pair_t *p, uint32_t ms) {
    for (uint32_t t = 0; t < ms; t++) {
        p->now++;
        for (int round = 0; round < 40; round++) {
            bool moved = false;
            can_frame_t f;
            if (isotp_poll(&p->a, p->now, &f) == CL_OK) {
                if (p->nlog < LOG_MAX) {
                    p->log[p->nlog] = f;
                    p->log_ms[p->nlog] = p->now;
                    p->nlog++;
                }
                CHECK(isotp_on_frame(&p->b, &f, p->now) == CL_OK);
                moved = true;
            }
            if (isotp_poll(&p->b, p->now, &f) == CL_OK) {
                if (p->nlog < LOG_MAX) {
                    p->log[p->nlog] = f;
                    p->log_ms[p->nlog] = p->now;
                    p->nlog++;
                }
                CHECK(isotp_on_frame(&p->a, &f, p->now) == CL_OK);
                moved = true;
            }
            if (!moved) {
                break;
            }
        }
    }
}

static void expect_transfer(uint8_t frame_len, size_t len, uint8_t bs, uint8_t stmin) {
    static pair_t p;
    static uint8_t msg[MSG_MAX];
    pair_init(&p, frame_len, bs, stmin);
    make_msg(msg, len, (uint8_t)len);
    REQUIRE(isotp_send(&p.a, msg, len, p.now) == CL_OK);
    pump(&p, 3000);
    CHECK(isotp_tx_state(&p.a) == ISOTP_TX_IDLE);
    CHECK(isotp_tx_result(&p.a) == CL_OK);
    const uint8_t *got = NULL;
    size_t got_len = 0;
    REQUIRE(isotp_rx_take(&p.b, &got, &got_len) == CL_OK);
    CHECK(got_len == len);
    CHECK(memcmp(got, msg, len) == 0);
    isotp_rx_release(&p.b);
    CHECK(isotp_rx_take(&p.b, &got, &got_len) == CL_AGAIN);
}

static void test_single_frames(void) {
    for (size_t len = 1; len <= 7; len++) {
        expect_transfer(8, len, 0, 0);
    }
    static pair_t p;
    static uint8_t msg[8];
    pair_init(&p, 8, 0, 0);
    make_msg(msg, 5, 1);
    REQUIRE(isotp_send(&p.a, msg, 5, 0) == CL_OK);
    pump(&p, 3);
    REQUIRE(p.nlog == 1);
    CHECK(p.log[0].id == 0x7E0 && p.log[0].len == 8);
    CHECK(p.log[0].data[0] == 0x05 && p.log[0].data[6] == 0xCC && p.log[0].data[7] == 0xCC);
}

static void test_multi_frame_lengths(void) {
    static const size_t lens[] = {8, 9, 13, 14, 15, 20, 100, 111, 112, 118, 119, 120, 500, 4095};
    for (size_t i = 0; i < sizeof(lens) / sizeof(lens[0]); i++) {
        expect_transfer(8, lens[i], 0, 0);
    }
}

static void test_frame_layout_and_sequence_wrap(void) {
    static pair_t p;
    static uint8_t msg[200];
    pair_init(&p, 8, 0, 0);
    make_msg(msg, 200, 3);
    REQUIRE(isotp_send(&p.a, msg, 200, 0) == CL_OK);
    pump(&p, 50);
    /* log: FF, FC, then CFs. 200 = 6 (FF) + 194 -> 28 CFs of 7 bytes */
    REQUIRE(p.nlog == 1 + 1 + 28);
    CHECK(p.log[0].data[0] == 0x10 && p.log[0].data[1] == 200);
    CHECK(p.log[1].id == 0x7E8 && p.log[1].data[0] == 0x30 && p.log[1].data[1] == 0 &&
          p.log[1].data[2] == 0);
    for (unsigned i = 0; i < 28; i++) {
        const can_frame_t *cf = &p.log[2 + i];
        CHECK(cf->data[0] == (uint8_t)(0x20 | ((i + 1U) & 0xFU)));
        CHECK(cf->len == 8);
    }
    /* the last CF has 194 - 27*7 = 5 data bytes and is padded */
    CHECK(p.log[29].data[6] == 0xCC);
}

static void test_block_size_and_stmin(void) {
    static pair_t p;
    static uint8_t msg[100];
    pair_init(&p, 8, 4, 5); /* every 4 CFs a new FC, 5 ms between CFs */
    make_msg(msg, 100, 9);
    REQUIRE(isotp_send(&p.a, msg, 100, 0) == CL_OK);
    pump(&p, 500);
    CHECK(isotp_tx_result(&p.a) == CL_OK && isotp_tx_state(&p.a) == ISOTP_TX_IDLE);
    /* 100 = 6 + 94 -> 14 CFs (13*7 = 91, then 3). FC at start and after 4, 8, 12 CFs. */
    unsigned fcs = 0;
    unsigned cfs = 0;
    uint32_t last_cf_ms = 0;
    for (unsigned i = 0; i < p.nlog; i++) {
        if (p.log[i].data[0] >> 4 == 3) {
            fcs++;
        }
        if (p.log[i].data[0] >> 4 == 2) {
            if (cfs % 4U != 0U) {
                CHECK(p.log_ms[i] - last_cf_ms > 5); /* STmin inside a block */
            }
            last_cf_ms = p.log_ms[i];
            cfs++;
        }
    }
    CHECK(cfs == 14);
    CHECK(fcs == 4);
    const uint8_t *got;
    size_t n;
    REQUIRE(isotp_rx_take(&p.b, &got, &n) == CL_OK);
    CHECK(n == 100 && memcmp(got, msg, 100) == 0);
}

static void test_sender_stops_after_a_block_and_waits(void) {
    /* A hand-made receiver: it grants 3 frames per flow control. The sender must send
     * exactly 3 consecutive frames, then wait, however long we poll. */
    isotp_t a;
    uint8_t buf[16];
    uint8_t msg[50];
    isotp_cfg_t c = cfg_for(0x10, 0x20, 8);
    c.timeout_ms = 1000;
    REQUIRE(isotp_init(&a, &c, buf, sizeof(buf)) == CL_OK);
    make_msg(msg, 50, 1);
    REQUIRE(isotp_send(&a, msg, 50, 0) == CL_OK);
    can_frame_t f;
    REQUIRE(isotp_poll(&a, 0, &f) == CL_OK); /* first frame */
    can_frame_t fc;
    memset(&fc, 0, sizeof(fc));
    fc.id = 0x20;
    fc.len = 3;
    fc.data[0] = 0x30;
    fc.data[1] = 3; /* block size */
    fc.data[2] = 0;
    uint8_t expect_sn = 1;
    /* 50 bytes = 6 in the first frame + 44 in 7 consecutive frames: blocks of 3, 3, 1 */
    static const unsigned blocks[3] = {3, 3, 1};
    for (unsigned b = 0; b < 3; b++) {
        CHECK(isotp_tx_state(&a) == ISOTP_TX_WAIT_FC);
        for (uint32_t t = 1; t < 50; t++) {
            CHECK(isotp_poll(&a, t, &f) == CL_AGAIN); /* nothing is sent while we wait */
        }
        REQUIRE(isotp_on_frame(&a, &fc, 50) == CL_OK);
        for (unsigned i = 0; i < blocks[b]; i++) {
            REQUIRE(isotp_poll(&a, 50, &f) == CL_OK);
            CHECK(f.data[0] == (uint8_t)(0x20U | (expect_sn & 0xFU)));
            expect_sn++;
        }
        if (b < 2) {
            CHECK(isotp_poll(&a, 50, &f) == CL_AGAIN);
        }
    }
    CHECK(isotp_tx_state(&a) == ISOTP_TX_IDLE && isotp_tx_result(&a) == CL_OK);
    CHECK(expect_sn == 8);
    /* and if the next flow control never comes, the sender gives up */
    REQUIRE(isotp_send(&a, msg, 50, 100) == CL_OK);
    REQUIRE(isotp_poll(&a, 100, &f) == CL_OK);
    REQUIRE(isotp_on_frame(&a, &fc, 100) == CL_OK);
    for (int i = 0; i < 3; i++) {
        REQUIRE(isotp_poll(&a, 100, &f) == CL_OK);
    }
    CHECK(isotp_poll(&a, 1200, &f) == CL_AGAIN);
    CHECK(isotp_tx_state(&a) == ISOTP_TX_IDLE && isotp_tx_result(&a) == CL_ERR_TIMEOUT);
}

/* Block size 0: one flow control for the whole message. 4095 bytes are 585 consecutive frames,
 * enough to wrap an 8-bit block counter twice (the bug in lishen2/isotp-c issue 39). */
static void test_block_size_zero_means_one_flow_control(void) {
    static pair_t p;
    static uint8_t msg[4095];
    pair_init(&p, 8, 0, 0);
    make_msg(msg, sizeof(msg), 7);
    REQUIRE(isotp_send(&p.a, msg, sizeof(msg), 0) == CL_OK);
    pump(&p, 100);
    CHECK(isotp_tx_result(&p.a) == CL_OK && isotp_tx_state(&p.a) == ISOTP_TX_IDLE);
    REQUIRE(p.nlog == 1U + 1U + 585U); /* FF, FC, CFs */
    unsigned fcs = 0;
    for (unsigned i = 0; i < p.nlog; i++) {
        fcs += (p.log[i].data[0] >> 4) == 3 ? 1U : 0U;
    }
    CHECK(fcs == 1U);
    const uint8_t *got;
    size_t n;
    REQUIRE(isotp_rx_take(&p.b, &got, &n) == CL_OK);
    CHECK(n == sizeof(msg) && memcmp(got, msg, n) == 0);
}

/* A frame built by hand can claim more bytes than data[] holds. It must be ignored: copying by
 * that length reads past the frame. The frame is on the heap so that AddressSanitizer sees it. */
static void test_frame_longer_than_64_is_ignored(void) {
    static uint8_t buf[512];
    const isotp_cfg_t c = cfg_for(0x7E8, 0x7E0, 8);
    isotp_t it;
    REQUIRE(isotp_init(&it, &c, buf, sizeof(buf)) == CL_OK);
    can_frame_t *f = calloc(1, sizeof(*f));
    REQUIRE(f != NULL);
    f->id = 0x7E0;
    f->len = 255;
    f->data[1] = 200; /* a single frame of 200 bytes */
    CHECK(isotp_on_frame(&it, f, 0) == CL_OK);
    CHECK(isotp_rx_state(&it) == ISOTP_RX_IDLE && it.rx_ignored == 1U);
    f->data[0] = 0x11; /* a first frame of 300 bytes */
    f->data[1] = 44;
    CHECK(isotp_on_frame(&it, f, 0) == CL_OK);
    CHECK(isotp_rx_state(&it) == ISOTP_RX_IDLE && it.rx_ignored == 2U);
    f->len = 65; /* the first length that does not fit */
    CHECK(isotp_on_frame(&it, f, 0) == CL_OK);
    CHECK(isotp_rx_state(&it) == ISOTP_RX_IDLE && it.rx_ignored == 3U);
    f->len = 64; /* the longest real frame is still taken */
    CHECK(isotp_on_frame(&it, f, 0) == CL_OK);
    CHECK(isotp_rx_state(&it) == ISOTP_RX_WAIT_CF && it.rx_ignored == 3U);
    free(f);
}

static void test_stmin_decoding(void) {
    /* Feed a sender hand-made flow control frames and look at the gaps. The clock counts whole
     * ms. A gap of n ticks can be as short as just over n - 1 ms, so n ms need n + 1 ticks. */
    static const struct {
        uint8_t stmin;
        uint32_t gap;
    } cases[] = {{0x00, 0}, {0x03, 3}, {0x7F, 127}, {0xF1, 1}, {0xF9, 1}, {0x80, 127}, {0xFF, 127}};
    for (size_t k = 0; k < sizeof(cases) / sizeof(cases[0]); k++) {
        isotp_t a;
        uint8_t buf[16];
        uint8_t msg[30];
        isotp_cfg_t c = cfg_for(0x10, 0x20, 8);
        c.timeout_ms = 5000;
        REQUIRE(isotp_init(&a, &c, buf, sizeof(buf)) == CL_OK);
        make_msg(msg, 30, 1);
        REQUIRE(isotp_send(&a, msg, 30, 0) == CL_OK);
        can_frame_t f;
        REQUIRE(isotp_poll(&a, 0, &f) == CL_OK); /* FF */
        can_frame_t fc;
        memset(&fc, 0, sizeof(fc));
        fc.id = 0x20;
        fc.len = 3;
        fc.data[0] = 0x30;
        fc.data[1] = 0;
        fc.data[2] = cases[k].stmin;
        REQUIRE(isotp_on_frame(&a, &fc, 10) == CL_OK);
        REQUIRE(isotp_poll(&a, 10, &f) == CL_OK); /* CF 1 at once */
        uint32_t t = 10;
        while (isotp_poll(&a, t, &f) == CL_AGAIN && t < 10000) {
            t++;
        }
        CHECK(t - 10 == ((cases[k].gap == 0U) ? 0U : cases[k].gap + 1U));
    }
}

static void test_fd_transfers(void) {
    expect_transfer(64, 1, 0, 0);
    expect_transfer(64, 7, 0, 0);
    expect_transfer(64, 8, 0, 0);
    expect_transfer(64, 62, 0, 0);
    expect_transfer(64, 63, 0, 0); /* first multi-frame size */
    expect_transfer(64, 1000, 0, 0);
    expect_transfer(64, 4095, 3, 1);
    expect_transfer(12, 100, 0, 0);
    expect_transfer(12, 10, 0, 0);
    expect_transfer(32, 300, 0, 0);
    static pair_t p;
    static uint8_t msg[200];
    pair_init(&p, 64, 0, 0);
    make_msg(msg, 62, 1);
    REQUIRE(isotp_send(&p.a, msg, 62, 0) == CL_OK);
    pump(&p, 3);
    REQUIRE(p.nlog == 1);
    CHECK((p.log[0].flags & CAN_FLAG_FD) != 0 && p.log[0].len == 64);
    CHECK(p.log[0].data[0] == 0x00 && p.log[0].data[1] == 62);
    /* every frame on the wire must carry a valid FD length */
    pair_init(&p, 64, 0, 0);
    make_msg(msg, 150, 1);
    REQUIRE(isotp_send(&p.a, msg, 150, 0) == CL_OK);
    pump(&p, 20);
    for (unsigned i = 0; i < p.nlog; i++) {
        uint8_t dlc;
        CHECK(can_len_to_dlc(p.log[i].len, true, &dlc) == CL_OK);
        CHECK(can_frame_validate(&p.log[i]) == CL_OK);
    }
}

static void test_flow_control_wait(void) {
    isotp_t a;
    uint8_t buf[16];
    uint8_t msg[30];
    isotp_cfg_t c = cfg_for(0x10, 0x20, 8);
    REQUIRE(isotp_init(&a, &c, buf, sizeof(buf)) == CL_OK);
    make_msg(msg, 30, 1);
    REQUIRE(isotp_send(&a, msg, 30, 0) == CL_OK);
    can_frame_t f;
    REQUIRE(isotp_poll(&a, 0, &f) == CL_OK);
    can_frame_t wait;
    memset(&wait, 0, sizeof(wait));
    wait.id = 0x20;
    wait.len = 3;
    wait.data[0] = 0x31;
    /* three WAITs are fine (max_wait = 3), each one restarts the timeout */
    for (uint32_t i = 1; i <= 3; i++) {
        CHECK(isotp_on_frame(&a, &wait, i * 80) == CL_OK);
        CHECK(isotp_tx_state(&a) == ISOTP_TX_WAIT_FC);
    }
    /* the fourth one aborts */
    CHECK(isotp_on_frame(&a, &wait, 400) == CL_OK);
    CHECK(isotp_tx_state(&a) == ISOTP_TX_IDLE && isotp_tx_result(&a) == CL_ERR_BUSY);
}

static void test_overflow_reply(void) {
    static pair_t p;
    static uint8_t msg[300];
    pair_init(&p, 8, 0, 0);
    /* shrink b's buffer */
    isotp_cfg_t cb = cfg_for(0x7E8, 0x7E0, 8);
    REQUIRE(isotp_init(&p.b, &cb, p.bbuf, 100) == CL_OK);
    make_msg(msg, 300, 1);
    REQUIRE(isotp_send(&p.a, msg, 300, 0) == CL_OK);
    pump(&p, 10);
    CHECK(isotp_tx_state(&p.a) == ISOTP_TX_IDLE);
    CHECK(isotp_tx_result(&p.a) == CL_ERR_OVERFLOW);
    CHECK(p.log[1].data[0] == 0x32);
    CHECK(isotp_rx_state(&p.b) == ISOTP_RX_IDLE);
    /* a message that fits still goes through afterwards */
    REQUIRE(isotp_send(&p.a, msg, 90, 0) == CL_OK);
    pump(&p, 50);
    CHECK(isotp_tx_result(&p.a) == CL_OK);
    const uint8_t *got;
    size_t n;
    CHECK(isotp_rx_take(&p.b, &got, &n) == CL_OK && n == 90);
}

static void test_timeouts(void) {
    /* sender never gets a flow control */
    isotp_t a;
    uint8_t buf[16];
    uint8_t msg[30];
    isotp_cfg_t c = cfg_for(0x10, 0x20, 8);
    c.timeout_ms = 100;
    REQUIRE(isotp_init(&a, &c, buf, sizeof(buf)) == CL_OK);
    make_msg(msg, 30, 1);
    uint32_t start = 0xFFFFFF00U; /* the clock wraps during the wait */
    REQUIRE(isotp_send(&a, msg, 30, start) == CL_OK);
    can_frame_t f;
    REQUIRE(isotp_poll(&a, start, &f) == CL_OK);
    CHECK(isotp_poll(&a, start + 100, &f) == CL_AGAIN);
    CHECK(isotp_tx_state(&a) == ISOTP_TX_WAIT_FC); /* exactly at the deadline: still waiting */
    CHECK(isotp_poll(&a, start + 101, &f) == CL_AGAIN);
    CHECK(isotp_tx_state(&a) == ISOTP_TX_IDLE && isotp_tx_result(&a) == CL_ERR_TIMEOUT);
    /* the endpoint is usable again */
    CHECK(isotp_send(&a, msg, 3, start + 200) == CL_OK);

    /* receiver stops getting CFs */
    static pair_t p;
    static uint8_t big[100];
    pair_init(&p, 8, 0, 0);
    make_msg(big, 100, 5);
    REQUIRE(isotp_send(&p.a, big, 100, 0) == CL_OK);
    can_frame_t g;
    REQUIRE(isotp_poll(&p.a, 1, &g) == CL_OK); /* FF only; b hears it, then silence */
    REQUIRE(isotp_on_frame(&p.b, &g, 1) == CL_OK);
    CHECK(isotp_rx_state(&p.b) == ISOTP_RX_WAIT_CF);
    CHECK(isotp_poll(&p.b, 2, &g) == CL_OK); /* FC goes out */
    CHECK(isotp_poll(&p.b, 150, &g) == CL_AGAIN);
    CHECK(isotp_rx_state(&p.b) == ISOTP_RX_IDLE);
    CHECK(isotp_rx_error(&p.b) == CL_ERR_TIMEOUT);
    CHECK(isotp_rx_error(&p.b) == CL_OK); /* cleared */
}

static void test_wrong_sequence_number(void) {
    static pair_t p;
    static uint8_t msg[100];
    pair_init(&p, 8, 0, 0);
    make_msg(msg, 100, 5);
    REQUIRE(isotp_send(&p.a, msg, 100, 0) == CL_OK);
    can_frame_t f;
    REQUIRE(isotp_poll(&p.a, 1, &f) == CL_OK);
    REQUIRE(isotp_on_frame(&p.b, &f, 1) == CL_OK);
    REQUIRE(isotp_poll(&p.b, 1, &f) == CL_OK);
    REQUIRE(isotp_on_frame(&p.a, &f, 1) == CL_OK);
    REQUIRE(isotp_poll(&p.a, 1, &f) == CL_OK); /* CF 1 */
    can_frame_t bad = f;
    bad.data[0] = 0x23; /* wrong number: 3 instead of 1 */
    CHECK(isotp_on_frame(&p.b, &bad, 2) == CL_OK);
    CHECK(isotp_rx_state(&p.b) == ISOTP_RX_IDLE);
    CHECK(isotp_rx_error(&p.b) == CL_ERR_SEQ);
    /* further CFs with no transfer going are ignored */
    CHECK(isotp_on_frame(&p.b, &f, 3) == CL_OK);
    CHECK(p.b.rx_ignored >= 1);
}

static void test_receive_buffer_busy(void) {
    static pair_t p;
    static uint8_t msg[8];
    pair_init(&p, 8, 0, 0);
    make_msg(msg, 4, 1);
    REQUIRE(isotp_send(&p.a, msg, 4, 0) == CL_OK);
    pump(&p, 3);
    make_msg(msg, 5, 2);
    REQUIRE(isotp_send(&p.a, msg, 5, 0) == CL_OK);
    pump(&p, 3);
    CHECK(p.b.rx_dropped == 1);
    const uint8_t *got;
    size_t n;
    REQUIRE(isotp_rx_take(&p.b, &got, &n) == CL_OK);
    CHECK(n == 4); /* the first message is still intact */
    isotp_rx_release(&p.b);
    REQUIRE(isotp_send(&p.a, msg, 5, 0) == CL_OK);
    pump(&p, 3);
    REQUIRE(isotp_rx_take(&p.b, &got, &n) == CL_OK);
    CHECK(n == 5);
}

/* A message that fits in a single frame must not come as a first frame. */
static void test_first_frame_too_short_is_ignored(void) {
    static const struct {
        uint8_t frame_len;
        uint8_t total;
        bool good;
    } cases[] = {{8, 7, false}, {8, 8, true}, {64, 62, false}, {64, 63, true}};
    for (size_t k = 0; k < sizeof(cases) / sizeof(cases[0]); k++) {
        isotp_t it;
        uint8_t buf[100];
        const isotp_cfg_t c = cfg_for(1, 2, cases[k].frame_len);
        REQUIRE(isotp_init(&it, &c, buf, sizeof(buf)) == CL_OK);
        can_frame_t f;
        memset(&f, 0, sizeof(f));
        f.id = 2;
        f.flags = (cases[k].frame_len > 8U) ? CAN_FLAG_FD : 0U;
        f.len = cases[k].frame_len;
        f.data[0] = 0x10;
        f.data[1] = cases[k].total;
        CHECK(isotp_on_frame(&it, &f, 0) == CL_OK);
        CHECK(isotp_rx_state(&it) == (cases[k].good ? ISOTP_RX_WAIT_CF : ISOTP_RX_IDLE));
        CHECK(it.rx_ignored == (cases[k].good ? 0U : 1U));
        CHECK(isotp_poll(&it, 0, &f) == (cases[k].good ? CL_OK : CL_AGAIN)); /* flow control */
    }
}

static void test_argument_checks(void) {
    isotp_t it;
    uint8_t buf[8];
    isotp_cfg_t c = cfg_for(1, 2, 8);
    CHECK(isotp_init(NULL, &c, buf, 8) == CL_ERR_ARG);
    CHECK(isotp_init(&it, NULL, buf, 8) == CL_ERR_ARG);
    CHECK(isotp_init(&it, &c, NULL, 8) == CL_ERR_ARG);
    CHECK(isotp_init(&it, &c, buf, 0) == CL_ERR_RANGE);
    c.frame_len = 9;
    CHECK(isotp_init(&it, &c, buf, 8) == CL_ERR_RANGE);
    c = cfg_for(0x800, 2, 8);
    CHECK(isotp_init(&it, &c, buf, 8) == CL_ERR_RANGE);
    c = cfg_for(1, 2, 8);
    c.stmin = 0x90;
    CHECK(isotp_init(&it, &c, buf, 8) == CL_ERR_RANGE);
    c.stmin = 0;
    REQUIRE(isotp_init(&it, &c, buf, 8) == CL_OK);
    const uint8_t m[8] = {0};
    CHECK(isotp_send(&it, m, 0, 0) == CL_ERR_RANGE);
    CHECK(isotp_send(&it, m, 4096, 0) == CL_ERR_RANGE);
    CHECK(isotp_send(&it, NULL, 4, 0) == CL_ERR_ARG);
    CHECK(isotp_send(&it, m, 4, 0) == CL_OK);
    CHECK(isotp_send(&it, m, 4, 0) == CL_ERR_BUSY);
    can_frame_t f;
    CHECK(isotp_poll(&it, 0, NULL) == CL_ERR_ARG);
    CHECK(isotp_poll(&it, 0, &f) == CL_OK);
    CHECK(isotp_poll(&it, 0, &f) == CL_AGAIN);
    /* frames with another id are not ours */
    memset(&f, 0, sizeof(f));
    f.id = 0x99;
    f.len = 1;
    CHECK(isotp_on_frame(&it, &f, 0) == CL_AGAIN);
    f.id = 2;
    f.flags = CAN_FLAG_EXT; /* same number, other kind of id */
    CHECK(isotp_on_frame(&it, &f, 0) == CL_AGAIN);
    const uint8_t *d;
    size_t n;
    CHECK(isotp_rx_take(&it, NULL, &n) == CL_ERR_ARG);
    CHECK(isotp_rx_take(&it, &d, &n) == CL_AGAIN);
}

/* Throw random frames at an endpoint: it must never crash or read out of range. */
static void test_random_frames_are_survivable(void) {
    isotp_t it;
    uint8_t buf[300];
    isotp_cfg_t c = cfg_for(1, 2, 8);
    REQUIRE(isotp_init(&it, &c, buf, sizeof(buf)) == CL_OK);
    uint32_t seed = 99;
    for (unsigned i = 0; i < 20000; i++) {
        can_frame_t f;
        memset(&f, 0, sizeof(f));
        f.id = 2;
        seed = seed * 1664525U + 1013904223U;
        f.flags = (uint8_t)(((seed >> 28) == 0U) ? CAN_FLAG_FD : 0U);
        static const uint8_t fdl[] = {0, 1, 3, 8, 8, 8, 12, 16, 24, 64};
        seed = seed * 1664525U + 1013904223U;
        f.len = (f.flags & CAN_FLAG_FD) != 0U ? fdl[(seed >> 16) % sizeof(fdl)]
                                              : (uint8_t)((seed >> 16) % 9U);
        for (unsigned k = 0; k < f.len; k++) {
            seed = seed * 1664525U + 1013904223U;
            f.data[k] = (uint8_t)(seed >> 24);
        }
        if (i % 3U == 0U && f.len > 0U) {
            f.data[0] = (uint8_t)((f.data[0] & 0x0FU) | ((i % 4U) << 4U));
        }
        CHECK(isotp_on_frame(&it, &f, i) == CL_OK);
        can_frame_t out;
        (void)isotp_poll(&it, i, &out);
        const uint8_t *d;
        size_t n;
        if (isotp_rx_take(&it, &d, &n) == CL_OK) {
            CHECK(n >= 1 && n <= sizeof(buf));
            isotp_rx_release(&it);
        }
    }
}

/* ---- the same protocol over the simulated bus, with traffic and faults ---- */

typedef struct {
    can_bus_t bus;
    int node_a;
    int node_b;
    int node_noise;
    isotp_t a;
    isotp_t b;
    uint8_t abuf[MSG_MAX];
    uint8_t bbuf[MSG_MAX];
} net_t;

static uint32_t net_ms(const net_t *n) {
    return (uint32_t)(n->bus.now_ns / 1000000ULL);
}

static bool time_reached(uint32_t now, uint32_t t) {
    return (int32_t)(now - t) >= 0;
}

static void net_run(net_t *n, uint32_t max_steps, bool noise) {
    uint32_t noise_id = 1;
    uint32_t next_noise_ms = 0;
    for (uint32_t step = 0; step < max_steps; step++) {
        can_frame_t f;
        const uint32_t now = net_ms(n);
        while (isotp_poll(&n->a, now, &f) == CL_OK) {
            CHECK(can_bus_send(&n->bus, n->node_a, &f) == CL_OK);
        }
        while (isotp_poll(&n->b, now, &f) == CL_OK) {
            CHECK(can_bus_send(&n->bus, n->node_b, &f) == CL_OK);
        }
        if (noise && time_reached(now, next_noise_ms)) {
            next_noise_ms = now + 1U; /* one high-priority frame per millisecond */
            can_frame_t nf;
            memset(&nf, 0, sizeof(nf));
            nf.id = 0x010 + (noise_id++ % 4U); /* beats the 0x7E0 range in arbitration */
            nf.len = 8;
            (void)can_bus_send(&n->bus, n->node_noise, &nf);
        }
        if (!can_bus_step(&n->bus)) {
            n->bus.now_ns += 1000000ULL; /* idle: let a millisecond pass */
        }
        while (can_bus_recv(&n->bus, n->node_a, &f) == CL_OK) {
            (void)isotp_on_frame(&n->a, &f, net_ms(n));
        }
        while (can_bus_recv(&n->bus, n->node_b, &f) == CL_OK) {
            (void)isotp_on_frame(&n->b, &f, net_ms(n));
        }
        if (isotp_tx_state(&n->a) == ISOTP_TX_IDLE && isotp_rx_state(&n->b) == ISOTP_RX_READY) {
            return;
        }
    }
}

static void net_setup(net_t *n, uint8_t frame_len, uint32_t bitrate) {
    memset(n, 0, sizeof(*n));
    REQUIRE(can_bus_init(&n->bus, bitrate) == CL_OK);
    n->node_a = can_bus_add_node(&n->bus, false);
    n->node_b = can_bus_add_node(&n->bus, false);
    n->node_noise = can_bus_add_node(&n->bus, false);
    isotp_cfg_t ca = cfg_for(0x7E0, 0x7E8, frame_len);
    isotp_cfg_t cb = cfg_for(0x7E8, 0x7E0, frame_len);
    cb.block_size = 8;
    cb.stmin = 1;
    ca.timeout_ms = 1000;
    cb.timeout_ms = 1000;
    CHECK(isotp_init(&n->a, &ca, n->abuf, sizeof(n->abuf)) == CL_OK);
    CHECK(isotp_init(&n->b, &cb, n->bbuf, sizeof(n->bbuf)) == CL_OK);
}

/* A layer below that reports back when the frames have really been sent. */
static void test_confirmed_send(void) {
    static uint8_t buf[64];
    static const uint8_t msg[5] = {1, 2, 3, 4, 5};
    isotp_t a;
    const isotp_cfg_t c = cfg_for(0x7E0, 0x7E8, 8);
    can_frame_t f;
    for (int confirm = 0; confirm <= 1; confirm++) {
        REQUIRE(isotp_init(&a, &c, buf, sizeof(buf)) == CL_OK);
        CHECK(!a.tx_confirm);
        a.tx_confirm = confirm == 1;
        CHECK(isotp_send(&a, msg, sizeof(msg), 0) == CL_OK);
        CHECK(isotp_tx_result(&a) == CL_AGAIN);
        isotp_tx_sent(&a); /* too early: no effect */
        CHECK(isotp_tx_state(&a) == ISOTP_TX_SEND_FIRST);
        CHECK(isotp_poll(&a, 0, &f) == CL_OK);
        if (confirm == 1) {
            CHECK(isotp_tx_state(&a) == ISOTP_TX_WAIT_SENT);
            CHECK(isotp_tx_result(&a) == CL_AGAIN);
            CHECK(isotp_send(&a, msg, sizeof(msg), 0) == CL_ERR_BUSY);
            CHECK(isotp_poll(&a, 100000, &f) == CL_AGAIN);
            isotp_tx_sent(&a);
        }
        CHECK(isotp_tx_state(&a) == ISOTP_TX_IDLE && isotp_tx_result(&a) == CL_OK);
        isotp_tx_fail(&a, CL_ERR_NO_ACK);
        isotp_tx_sent(&a); /* too late: no effect */
        CHECK(isotp_tx_result(&a) == CL_ERR_NO_ACK);
    }
}

static void test_over_the_bus_with_noise(void) {
    static net_t n;
    static uint8_t msg[1500];
    net_setup(&n, 8, 500000);
    make_msg(msg, 1500, 0x42);
    REQUIRE(isotp_send(&n.a, msg, 1500, 0) == CL_OK);
    net_run(&n, 20000, true);
    CHECK(isotp_tx_result(&n.a) == CL_OK);
    const uint8_t *got;
    size_t len;
    REQUIRE(isotp_rx_take(&n.b, &got, &len) == CL_OK);
    CHECK(len == 1500 && memcmp(got, msg, 1500) == 0);
    CHECK(n.bus.node[n.node_a].arb_lost > 0); /* the noise really did win some rounds */
}

static void test_over_the_bus_with_bit_errors(void) {
    static net_t n;
    static uint8_t msg[600];
    net_setup(&n, 8, 500000);
    make_msg(msg, 600, 0x17);
    can_bus_inject_bit_flip(&n.bus, 40, 6); /* the next 6 frames get one bit flipped */
    REQUIRE(isotp_send(&n.a, msg, 600, 0) == CL_OK);
    net_run(&n, 20000, false);
    CHECK(isotp_tx_result(&n.a) == CL_OK);
    const uint8_t *got;
    size_t len;
    REQUIRE(isotp_rx_take(&n.b, &got, &len) == CL_OK);
    CHECK(len == 600 && memcmp(got, msg, 600) == 0);
    CHECK(n.bus.node[n.node_a].tx_errors == 6);
}

/* One received frame: control byte, second byte, and the rest filled up. */
static void feed(isotp_t *it, uint8_t pci, uint8_t second, uint8_t fill, uint32_t now) {
    can_frame_t f;
    memset(&f, 0, sizeof(f));
    f.id = it->cfg.rx_id;
    f.len = 8;
    memset(f.data, fill, 8);
    f.data[0] = pci;
    f.data[1] = second;
    CHECK(isotp_on_frame(it, &f, now) == CL_OK);
}

/* The sender gave up its message and starts one that is too long for our buffer. The old
 * reception is over. If it went on, a flow control still under way could make the sender go on
 * too, and the new message's data would be glued to the old one. */
static void test_too_long_message_ends_the_reception(void) {
    static uint8_t buf[130];
    const isotp_cfg_t c = cfg_for(0x7E8, 0x7E0, 8);
    isotp_t it;
    REQUIRE(isotp_init(&it, &c, buf, sizeof(buf)) == CL_OK);
    feed(&it, 0x10, 125, 0xAA, 0);
    for (unsigned k = 1; k <= 16U; k++) {
        feed(&it, (uint8_t)(0x20U + k % 16U), 0xAA, 0xAA, 0);
    }
    REQUIRE(isotp_rx_state(&it) == ISOTP_RX_WAIT_CF);
    feed(&it, 0x10, 200, 0xBB, 0);
    CHECK(isotp_rx_state(&it) == ISOTP_RX_IDLE);
    CHECK(isotp_rx_error(&it) == CL_ERR_OVERFLOW);
    feed(&it, 0x21, 0xBB, 0xBB, 0);
    const uint8_t *got = NULL;
    size_t len = 0;
    CHECK(isotp_rx_take(&it, &got, &len) == CL_AGAIN);

    /* The same with a single frame, which is too long only for a tiny buffer. */
    const isotp_cfg_t fd = cfg_for(0x7E8, 0x7E0, 64);
    REQUIRE(isotp_init(&it, &fd, buf, 20) == CL_OK);
    feed(&it, 0x10, 20, 0xAA, 0);
    REQUIRE(isotp_rx_state(&it) == ISOTP_RX_WAIT_CF);
    can_frame_t f;
    memset(&f, 0, sizeof(f));
    f.id = 0x7E0;
    f.flags = CAN_FLAG_FD;
    f.len = 32;
    f.data[1] = 30;
    CHECK(isotp_on_frame(&it, &f, 0) == CL_OK);
    CHECK(isotp_rx_state(&it) == ISOTP_RX_IDLE);
    CHECK(isotp_rx_error(&it) == CL_ERR_OVERFLOW);
}

/* "Go on" may only be sent for a reception that still runs. The sender would send the whole
 * message to nobody and report success. */
static void test_no_go_on_for_a_dead_reception(void) {
    static uint8_t buf[130];
    const isotp_cfg_t c = cfg_for(0x7E8, 0x7E0, 8);
    isotp_t it;
    can_frame_t out;
    REQUIRE(isotp_init(&it, &c, buf, sizeof(buf)) == CL_OK);
    feed(&it, 0x10, 100, 0xAA, 0); /* nobody polls until the time is up */
    CHECK(isotp_poll(&it, c.timeout_ms + 1U, &out) == CL_AGAIN);
    CHECK(isotp_rx_error(&it) == CL_ERR_TIMEOUT);

    feed(&it, 0x10, 100, 0xAA, 500);
    feed(&it, 0x03, 0xBB, 0xBB, 500); /* a single frame takes its place */
    CHECK(isotp_rx_state(&it) == ISOTP_RX_READY);
    CHECK(isotp_poll(&it, 500, &out) == CL_AGAIN);
}

/* Not a bug of this code but a limit of ISO-TP: there is no checksum and no message number, only
 * a 4-bit sequence number. If three frames get lost at the right place and nobody notices, the
 * receiver builds one message out of two. A program that must know needs its own checksum. */
static void test_limit_of_the_sequence_number(void) {
    static uint8_t buf[130];
    const isotp_cfg_t c = cfg_for(0x7E8, 0x7E0, 8);
    isotp_t it;
    REQUIRE(isotp_init(&it, &c, buf, sizeof(buf)) == CL_OK);
    feed(&it, 0x10, 20, 0xAA, 0);
    feed(&it, 0x21, 0xAA, 0xAA, 0);
    /* lost: the last frame of this message, and the first two of the next one */
    feed(&it, 0x22, 0xBB, 0xBB, 0);
    const uint8_t *got = NULL;
    size_t len = 0;
    REQUIRE(isotp_rx_take(&it, &got, &len) == CL_OK);
    CHECK(len == 20 && got[12] == 0xAA && got[13] == 0xBB);
}

static void test_fd_over_the_bus(void) {
    static net_t n;
    static uint8_t msg[2000];
    net_setup(&n, 64, 1000000);
    make_msg(msg, 2000, 0x99);
    REQUIRE(isotp_send(&n.a, msg, 2000, 0) == CL_OK);
    net_run(&n, 20000, true);
    CHECK(isotp_tx_result(&n.a) == CL_OK);
    const uint8_t *got;
    size_t len;
    REQUIRE(isotp_rx_take(&n.b, &got, &len) == CL_OK);
    CHECK(len == 2000 && memcmp(got, msg, 2000) == 0);
}

void run_isotp_tests(void) {
    RUN(test_single_frames);
    RUN(test_multi_frame_lengths);
    RUN(test_frame_layout_and_sequence_wrap);
    RUN(test_block_size_and_stmin);
    RUN(test_block_size_zero_means_one_flow_control);
    RUN(test_sender_stops_after_a_block_and_waits);
    RUN(test_frame_longer_than_64_is_ignored);
    RUN(test_stmin_decoding);
    RUN(test_fd_transfers);
    RUN(test_flow_control_wait);
    RUN(test_overflow_reply);
    RUN(test_timeouts);
    RUN(test_wrong_sequence_number);
    RUN(test_receive_buffer_busy);
    RUN(test_first_frame_too_short_is_ignored);
    RUN(test_argument_checks);
    RUN(test_random_frames_are_survivable);
    RUN(test_confirmed_send);
    RUN(test_over_the_bus_with_noise);
    RUN(test_over_the_bus_with_bit_errors);
    RUN(test_fd_over_the_bus);
    RUN(test_too_long_message_ends_the_reception);
    RUN(test_no_go_on_for_a_dead_reception);
    RUN(test_limit_of_the_sequence_number);
}
