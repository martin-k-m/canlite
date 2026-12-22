#include <string.h>

#include "canlite/i2c.h"
#include "minitest.h"
#include "tests.h"

/* A register-file slave: a pointer byte, then data. Like most I2C sensors. */
typedef struct {
    uint8_t regs[16];
    uint8_t ptr;
    bool ptr_next; /* the next written byte is the pointer */
    unsigned writes;
    unsigned ends;
    unsigned nack_after; /* NACK data bytes after this many (0 = never) */
    bool refuse_addr;
} regdev_t;

static bool reg_on_addr(void *ctx, bool is_read) {
    regdev_t *d = (regdev_t *)ctx;
    if (!is_read) {
        d->ptr_next = true;
    }
    return !d->refuse_addr;
}

static bool reg_on_write(void *ctx, uint8_t byte) {
    regdev_t *d = (regdev_t *)ctx;
    if (d->nack_after != 0 && d->writes >= d->nack_after) {
        return false;
    }
    d->writes++;
    if (d->ptr_next) {
        d->ptr = (uint8_t)(byte & 0x0F);
        d->ptr_next = false;
    } else {
        d->regs[d->ptr] = byte;
        d->ptr = (uint8_t)((d->ptr + 1U) & 0x0F);
    }
    return true;
}

static uint8_t reg_on_read(void *ctx) {
    regdev_t *d = (regdev_t *)ctx;
    uint8_t v = d->regs[d->ptr];
    d->ptr = (uint8_t)((d->ptr + 1U) & 0x0F);
    return v;
}

static void reg_on_end(void *ctx) {
    ((regdev_t *)ctx)->ends++;
}

static const i2c_slave_ops_t k_reg_ops = {reg_on_addr, reg_on_write, reg_on_read, reg_on_end};

typedef struct {
    i2c_event_t ev[64];
    unsigned n;
} evlog_t;

static void evsink(void *ctx, const i2c_event_t *ev) {
    evlog_t *l = (evlog_t *)ctx;
    if (l->n < 64U) {
        l->ev[l->n] = *ev;
        l->n++;
    }
}

typedef struct {
    i2c_bus_t bus;
    i2c_master_t m1;
    i2c_master_t m2;
    i2c_slave_t s1;
    i2c_slave_t s2;
    regdev_t d1;
    regdev_t d2;
    evlog_t log;
} rig_t;

static void rig_init(rig_t *r, uint32_t hz) {
    memset(r, 0, sizeof(*r));
    REQUIRE(i2c_bus_init(&r->bus, hz) == CL_OK);
    i2c_master_init(&r->m1);
    i2c_master_init(&r->m2);
    i2c_slave_init(&r->s1, 0x48, &k_reg_ops, &r->d1);
    i2c_slave_init(&r->s2, 0x50, &k_reg_ops, &r->d2);
    for (uint8_t i = 0; i < 16; i++) {
        r->d1.regs[i] = (uint8_t)(0xA0 + i);
        r->d2.regs[i] = (uint8_t)(0xB0 + i);
    }
    CHECK(i2c_bus_add_master(&r->bus, &r->m1) == CL_OK);
    CHECK(i2c_bus_add_master(&r->bus, &r->m2) == CL_OK);
    CHECK(i2c_bus_add_slave(&r->bus, &r->s1) == CL_OK);
    CHECK(i2c_bus_add_slave(&r->bus, &r->s2) == CL_OK);
    i2c_bus_set_event_sink(&r->bus, evsink, &r->log);
}

static i2c_txn_t txn(uint8_t addr, const uint8_t *w, size_t wl, uint8_t *rd, size_t rl) {
    i2c_txn_t t;
    t.addr7 = addr;
    t.wbuf = w;
    t.wlen = wl;
    t.rbuf = rd;
    t.rlen = rl;
    return t;
}

static void expect_line(const evlog_t *l, unsigned i, const char *want) {
    char buf[80];
    REQUIRE(i < l->n);
    REQUIRE(i2c_event_format(&l->ev[i], "i2c0", buf, sizeof(buf)) > 0);
    const char *space = strchr(buf, ' '); /* skip the time stamp */
    REQUIRE(space != NULL);
    if (strcmp(space + 1, want) != 0) {
        printf("  line %u: got \"%s\", want \"%s\"\n", i, space + 1, want);
    }
    CHECK(strcmp(space + 1, want) == 0);
}

static void test_write_one_register(void) {
    static rig_t r;
    rig_init(&r, 100000);
    const uint8_t w[] = {0x03, 0x5A}; /* pointer 3, value 0x5A */
    i2c_txn_t t = txn(0x48, w, 2, NULL, 0);
    REQUIRE(i2c_master_submit(&r.m1, &t) == CL_OK);
    CHECK(i2c_master_busy(&r.m1));
    CHECK(i2c_bus_run_until_idle(&r.bus, 2000));
    CHECK(!i2c_master_busy(&r.m1));
    CHECK(i2c_master_result(&r.m1) == CL_OK);
    CHECK(r.m1.written == 2);
    CHECK(r.d1.regs[3] == 0x5A);
    CHECK(r.d1.ends == 1);
    REQUIRE(r.log.n == 5);
    expect_line(&r.log, 0, "i2c0 START");
    expect_line(&r.log, 1, "i2c0 ADDR 48 W ACK");
    expect_line(&r.log, 2, "i2c0 DATA 03 ACK");
    expect_line(&r.log, 3, "i2c0 DATA 5A ACK");
    expect_line(&r.log, 4, "i2c0 STOP");
}

static void test_bit_timing_is_four_ticks_per_bit(void) {
    static rig_t r;
    rig_init(&r, 100000);
    CHECK(r.bus.tick_ns == 2500);
    const uint8_t w[] = {0x01, 0x02};
    i2c_txn_t t = txn(0x48, w, 2, NULL, 0);
    REQUIRE(i2c_master_submit(&r.m1, &t) == CL_OK);
    CHECK(i2c_bus_run_until_idle(&r.bus, 2000));
    REQUIRE(r.log.n == 5);
    /* between two byte-ends there are 9 clock periods = 36 ticks = 90 us at 100 kHz */
    CHECK(r.log.ev[2].t_ns - r.log.ev[1].t_ns == 36ULL * 2500ULL);
    CHECK(r.log.ev[3].t_ns - r.log.ev[2].t_ns == 36ULL * 2500ULL);
    /* the same at 400 kHz takes a quarter of the time per tick */
    rig_init(&r, 400000);
    CHECK(r.bus.tick_ns == 625);
    REQUIRE(i2c_master_submit(&r.m1, &t) == CL_OK);
    CHECK(i2c_bus_run_until_idle(&r.bus, 2000));
    CHECK(r.log.ev[3].t_ns - r.log.ev[2].t_ns == 36ULL * 625ULL);
}

static void test_read_bytes(void) {
    static rig_t r;
    rig_init(&r, 100000);
    uint8_t rd[3] = {0, 0, 0};
    i2c_txn_t t = txn(0x50, NULL, 0, rd, 3); /* read from pointer 0 */
    REQUIRE(i2c_master_submit(&r.m1, &t) == CL_OK);
    CHECK(i2c_bus_run_until_idle(&r.bus, 2000));
    CHECK(i2c_master_result(&r.m1) == CL_OK);
    CHECK(rd[0] == 0xB0 && rd[1] == 0xB1 && rd[2] == 0xB2);
    CHECK(r.m1.read_done == 3);
    REQUIRE(r.log.n == 6);
    expect_line(&r.log, 1, "i2c0 ADDR 50 R ACK");
    expect_line(&r.log, 2, "i2c0 DATA B0 ACK");
    expect_line(&r.log, 3, "i2c0 DATA B1 ACK");
    expect_line(&r.log, 4, "i2c0 DATA B2 NACK"); /* the master NACKs the last byte */
    expect_line(&r.log, 5, "i2c0 STOP");
}

static void test_write_then_read_with_repeated_start(void) {
    static rig_t r;
    rig_init(&r, 100000);
    const uint8_t w[] = {0x05};
    uint8_t rd[2] = {0, 0};
    i2c_txn_t t = txn(0x48, w, 1, rd, 2);
    REQUIRE(i2c_master_submit(&r.m1, &t) == CL_OK);
    CHECK(i2c_bus_run_until_idle(&r.bus, 3000));
    CHECK(i2c_master_result(&r.m1) == CL_OK);
    CHECK(rd[0] == 0xA5 && rd[1] == 0xA6);
    REQUIRE(r.log.n == 8);
    expect_line(&r.log, 0, "i2c0 START");
    expect_line(&r.log, 1, "i2c0 ADDR 48 W ACK");
    expect_line(&r.log, 2, "i2c0 DATA 05 ACK");
    expect_line(&r.log, 3, "i2c0 RSTART");
    expect_line(&r.log, 4, "i2c0 ADDR 48 R ACK");
    expect_line(&r.log, 5, "i2c0 DATA A5 ACK");
    expect_line(&r.log, 6, "i2c0 DATA A6 NACK");
    expect_line(&r.log, 7, "i2c0 STOP");
    /* the slave was told twice that a transfer ended: repeated start and stop */
    CHECK(r.d1.ends == 2);
}

static void test_nack_on_address(void) {
    static rig_t r;
    rig_init(&r, 100000);
    const uint8_t w[] = {0x00};
    i2c_txn_t t = txn(0x33, w, 1, NULL, 0); /* nobody has this address */
    REQUIRE(i2c_master_submit(&r.m1, &t) == CL_OK);
    CHECK(i2c_bus_run_until_idle(&r.bus, 2000));
    CHECK(i2c_master_result(&r.m1) == CL_ERR_NACK_ADDR);
    CHECK(r.m1.written == 0);
    REQUIRE(r.log.n == 3);
    expect_line(&r.log, 1, "i2c0 ADDR 33 W NACK");
    expect_line(&r.log, 2, "i2c0 STOP"); /* the master still ends the transaction cleanly */
    /* a slave that refuses its own address */
    r.d1.refuse_addr = true;
    r.log.n = 0;
    t = txn(0x48, w, 1, NULL, 0);
    REQUIRE(i2c_master_submit(&r.m1, &t) == CL_OK);
    CHECK(i2c_bus_run_until_idle(&r.bus, 2000));
    CHECK(i2c_master_result(&r.m1) == CL_ERR_NACK_ADDR);
    /* probe: address only */
    r.d1.refuse_addr = false;
    t = txn(0x48, NULL, 0, NULL, 0);
    REQUIRE(i2c_master_submit(&r.m1, &t) == CL_OK);
    CHECK(i2c_bus_run_until_idle(&r.bus, 2000));
    CHECK(i2c_master_result(&r.m1) == CL_OK);
}

static void test_nack_on_data(void) {
    static rig_t r;
    rig_init(&r, 100000);
    r.d1.nack_after = 2; /* accepts the pointer and one data byte */
    const uint8_t w[] = {0x00, 0x11, 0x22, 0x33};
    i2c_txn_t t = txn(0x48, w, 4, NULL, 0);
    REQUIRE(i2c_master_submit(&r.m1, &t) == CL_OK);
    CHECK(i2c_bus_run_until_idle(&r.bus, 3000));
    CHECK(i2c_master_result(&r.m1) == CL_ERR_NACK_DATA);
    CHECK(r.m1.written == 2);
    CHECK(r.d1.regs[0] == 0x11 && r.d1.regs[1] == 0xA1);
    CHECK(r.log.ev[r.log.n - 2].kind == I2C_EV_DATA && !r.log.ev[r.log.n - 2].ack);
    CHECK(r.log.ev[r.log.n - 1].kind == I2C_EV_STOP);
}

static void test_clock_stretching(void) {
    static rig_t r;
    rig_init(&r, 100000);
    const uint8_t w[] = {0x02, 0x77};
    i2c_txn_t t = txn(0x48, w, 2, NULL, 0);
    REQUIRE(i2c_master_submit(&r.m1, &t) == CL_OK);
    CHECK(i2c_bus_run_until_idle(&r.bus, 3000));
    const uint64_t plain = r.log.ev[4].t_ns - r.log.ev[0].t_ns;

    rig_init(&r, 100000);
    r.s1.stretch_ticks = 50; /* the slave holds SCL low for 50 ticks after each byte */
    REQUIRE(i2c_master_submit(&r.m1, &t) == CL_OK);
    CHECK(i2c_bus_run_until_idle(&r.bus, 3000));
    CHECK(i2c_master_result(&r.m1) == CL_OK);
    CHECK(r.d1.regs[2] == 0x77);
    const uint64_t slow = r.log.ev[4].t_ns - r.log.ev[0].t_ns;
    /* three bytes (address, pointer, data) each stretched: at least 3 * 45 ticks longer */
    CHECK(slow >= plain + 3ULL * 45ULL * 2500ULL);
    CHECK(slow <= plain + 3ULL * 60ULL * 2500ULL);

    /* a master that is not willing to wait that long gives up */
    rig_init(&r, 100000);
    r.s1.stretch_ticks = 500;
    r.m1.timeout_ticks = 100;
    REQUIRE(i2c_master_submit(&r.m1, &t) == CL_OK);
    /* The master walked away in the middle of a byte, and the slave still holds
     * SDA low for its ACK. That is a stuck bus: it never becomes idle by itself. */
    CHECK(!i2c_bus_run_until_idle(&r.bus, 5000));
    CHECK(i2c_master_result(&r.m1) == CL_ERR_TIMEOUT);
    CHECK(!r.bus.sda);
}

static void test_bus_clear_frees_a_stuck_slave(void) {
    static rig_t r;
    rig_init(&r, 100000);
    const uint8_t w[] = {0x00, 0x01};
    i2c_txn_t t = txn(0x48, w, 2, NULL, 0);
    r.s1.stretch_ticks = 300;
    r.m1.timeout_ticks = 100;
    REQUIRE(i2c_master_submit(&r.m1, &t) == CL_OK);
    CHECK(!i2c_bus_run_until_idle(&r.bus, 5000)); /* the stuck bus of the test above */
    CHECK(!r.bus.sda);
    /* UM10204 3.1.16: clock until SDA is released, then STOP. Wait for the slave's stretch. */
    r.m1.timeout_ticks = 2000;
    REQUIRE(i2c_master_bus_clear(&r.m1) == CL_OK);
    CHECK(i2c_master_bus_clear(&r.m1) == CL_ERR_BUSY); /* already running */
    CHECK(i2c_bus_run_until_idle(&r.bus, 5000));
    CHECK(i2c_master_result(&r.m1) == CL_OK);
    CHECK(r.bus.sda && r.bus.scl);
    CHECK(r.log.n > 0U && r.log.ev[r.log.n - 1U].kind == I2C_EV_STOP); /* it ends with a STOP */
    /* and the bus works again */
    r.s1.stretch_ticks = 0;
    REQUIRE(i2c_master_submit(&r.m1, &t) == CL_OK);
    CHECK(i2c_bus_run_until_idle(&r.bus, 5000));
    CHECK(i2c_master_result(&r.m1) == CL_OK);
    CHECK(r.d1.regs[0] == 0x01);
}

static void test_bus_clear_gives_up_after_nine_pulses(void) {
    static rig_t r;
    rig_init(&r, 100000);
    r.m2.pull_sda = true; /* a dead device holds SDA low for good */
    unsigned scl_falls = 0;
    REQUIRE(i2c_master_bus_clear(&r.m1) == CL_OK);
    bool prev = r.bus.scl;
    for (int i = 0; i < 400 && i2c_master_busy(&r.m1); i++) {
        i2c_bus_tick(&r.bus);
        scl_falls += (prev && !r.bus.scl) ? 1U : 0U;
        prev = r.bus.scl;
    }
    CHECK(!i2c_master_busy(&r.m1));
    CHECK(i2c_master_result(&r.m1) == CL_ERR_BUSY);
    CHECK(scl_falls == 9U);
    CHECK(i2c_master_bus_clear(NULL) == CL_ERR_ARG);
}

static void test_bus_clear_on_a_free_bus_is_just_a_stop(void) {
    static rig_t r;
    rig_init(&r, 100000);
    REQUIRE(i2c_master_bus_clear(&r.m1) == CL_OK);
    CHECK(i2c_bus_run_until_idle(&r.bus, 500));
    CHECK(i2c_master_result(&r.m1) == CL_OK);
    CHECK(r.bus.sda && r.bus.scl);
}

static void test_two_masters_one_waits(void) {
    static rig_t r;
    rig_init(&r, 100000);
    const uint8_t w1[] = {0x00, 0x01};
    const uint8_t w2[] = {0x00, 0x02};
    i2c_txn_t t1 = txn(0x48, w1, 2, NULL, 0);
    i2c_txn_t t2 = txn(0x50, w2, 2, NULL, 0);
    REQUIRE(i2c_master_submit(&r.m1, &t1) == CL_OK);
    for (int i = 0; i < 6; i++) { /* m1 is well into its START before m2 looks */
        i2c_bus_tick(&r.bus);
    }
    REQUIRE(i2c_master_submit(&r.m2, &t2) == CL_OK);
    CHECK(i2c_bus_run_until_idle(&r.bus, 6000));
    CHECK(i2c_master_result(&r.m1) == CL_OK);
    CHECK(i2c_master_result(&r.m2) == CL_OK);
    CHECK(r.d1.regs[0] == 0x01 && r.d2.regs[0] == 0x02);
    /* two complete transactions one after the other: START ... STOP START ... STOP */
    unsigned starts = 0;
    unsigned stops = 0;
    for (unsigned i = 0; i < r.log.n; i++) {
        starts += (r.log.ev[i].kind == I2C_EV_START) ? 1U : 0U;
        stops += (r.log.ev[i].kind == I2C_EV_STOP) ? 1U : 0U;
    }
    CHECK(starts == 2 && stops == 2);
}

static void test_arbitration_lowest_address_wins(void) {
    static rig_t r;
    rig_init(&r, 100000);
    const uint8_t w1[] = {0x00, 0x01};
    const uint8_t w2[] = {0x00, 0x02};
    i2c_txn_t t1 = txn(0x48, w1, 2, NULL, 0);
    i2c_txn_t t2 = txn(0x50, w2, 2, NULL, 0);
    /* both are submitted before the first tick: they START in the same tick */
    REQUIRE(i2c_master_submit(&r.m1, &t1) == CL_OK);
    REQUIRE(i2c_master_submit(&r.m2, &t2) == CL_OK);
    CHECK(i2c_bus_run_until_idle(&r.bus, 6000));
    CHECK(i2c_master_result(&r.m1) == CL_OK);           /* 0x48 = 1001000 wins */
    CHECK(i2c_master_result(&r.m2) == CL_ERR_ARB_LOST); /* 0x50 = 1010000 sent a 1 into a 0 */
    CHECK(r.d1.regs[0] == 0x01);
    CHECK(r.d2.regs[0] == 0xB0); /* the loser wrote nothing */
    /* the winner's transaction is intact on the wire */
    expect_line(&r.log, 1, "i2c0 ADDR 48 W ACK");
    CHECK(r.log.ev[r.log.n - 1].kind == I2C_EV_STOP);
    /* the loser can simply try again */
    REQUIRE(i2c_master_submit(&r.m2, &t2) == CL_OK);
    CHECK(i2c_bus_run_until_idle(&r.bus, 6000));
    CHECK(i2c_master_result(&r.m2) == CL_OK);
    CHECK(r.d2.regs[0] == 0x02);
}

static void test_arbitration_inside_data(void) {
    static rig_t r;
    rig_init(&r, 100000);
    /* same address, different data: arbitration is decided in the data byte */
    const uint8_t w1[] = {0x04, 0x0F};
    const uint8_t w2[] = {0x04, 0x1F};
    i2c_txn_t t1 = txn(0x48, w1, 2, NULL, 0);
    i2c_txn_t t2 = txn(0x48, w2, 2, NULL, 0);
    REQUIRE(i2c_master_submit(&r.m1, &t1) == CL_OK);
    REQUIRE(i2c_master_submit(&r.m2, &t2) == CL_OK);
    CHECK(i2c_bus_run_until_idle(&r.bus, 6000));
    CHECK(i2c_master_result(&r.m1) == CL_OK);
    CHECK(i2c_master_result(&r.m2) == CL_ERR_ARB_LOST); /* 0x1F sends a 1 where 0x0F sends 0 */
    CHECK(r.d1.regs[4] == 0x0F);
}

static void test_busy_bus_timeout(void) {
    static rig_t r;
    rig_init(&r, 100000);
    /* a stuck device holds SDA low forever: the bus is never free */
    r.m2.pull_sda = true;
    r.m1.timeout_ticks = 50;
    const uint8_t w[] = {0x00};
    i2c_txn_t t = txn(0x48, w, 1, NULL, 0);
    REQUIRE(i2c_master_submit(&r.m1, &t) == CL_OK);
    CHECK(!i2c_bus_run_until_idle(&r.bus, 500));
    for (int i = 0; i < 200; i++) {
        i2c_bus_tick(&r.bus);
    }
    CHECK(!i2c_master_busy(&r.m1));
    CHECK(i2c_master_result(&r.m1) == CL_ERR_BUSY);
}

static void test_submit_validation(void) {
    i2c_master_t m;
    i2c_master_init(&m);
    const uint8_t b[2] = {0, 0};
    i2c_txn_t t = txn(0x48, b, 2, NULL, 0);
    CHECK(i2c_master_submit(NULL, &t) == CL_ERR_ARG);
    CHECK(i2c_master_submit(&m, NULL) == CL_ERR_ARG);
    t.addr7 = 0x80;
    CHECK(i2c_master_submit(&m, &t) == CL_ERR_RANGE);
    t.addr7 = 0x48;
    t.wbuf = NULL;
    CHECK(i2c_master_submit(&m, &t) == CL_ERR_ARG);
    t = txn(0x48, NULL, 0, NULL, 4);
    CHECK(i2c_master_submit(&m, &t) == CL_ERR_ARG);
    t = txn(0x48, b, 2, NULL, 0);
    CHECK(i2c_master_submit(&m, &t) == CL_OK);
    CHECK(i2c_master_submit(&m, &t) == CL_ERR_BUSY);
    i2c_bus_t bus;
    CHECK(i2c_bus_init(&bus, 10) == CL_ERR_RANGE);
    CHECK(i2c_bus_init(NULL, 100000) == CL_ERR_ARG);
}

static void test_random_register_traffic(void) {
    static rig_t r;
    rig_init(&r, 400000);
    uint32_t seed = 2024;
    uint8_t model1[16];
    uint8_t model2[16];
    memcpy(model1, r.d1.regs, 16);
    memcpy(model2, r.d2.regs, 16);
    for (int round = 0; round < 150; round++) {
        seed = seed * 1664525U + 1013904223U;
        const bool to_second = ((seed >> 20) & 1U) != 0U;
        const regdev_t *dev = to_second ? &r.d2 : &r.d1;
        uint8_t *model = to_second ? model2 : model1;
        r.s1.stretch_ticks = (seed >> 24) % 3U == 0U ? 12U : 0U;
        r.s2.stretch_ticks = (seed >> 26) % 2U == 0U ? 5U : 0U;
        const uint8_t reg = (uint8_t)((seed >> 8) & 0x0FU);
        const unsigned count = 1U + ((seed >> 12) % 3U);
        uint8_t w[5];
        w[0] = reg;
        for (unsigned i = 0; i < count; i++) {
            w[1 + i] = (uint8_t)(seed >> (i * 3U));
        }
        i2c_txn_t t = txn(to_second ? 0x50 : 0x48, w, 1 + count, NULL, 0);
        REQUIRE(i2c_master_submit(&r.m1, &t) == CL_OK);
        CHECK(i2c_bus_run_until_idle(&r.bus, 20000));
        CHECK(i2c_master_result(&r.m1) == CL_OK);
        for (unsigned i = 0; i < count; i++) {
            model[(reg + i) & 0x0FU] = w[1 + i];
        }
        /* read it back with a repeated start */
        uint8_t rd[4] = {0};
        const uint8_t ptr[1] = {reg};
        i2c_txn_t rt = txn(to_second ? 0x50 : 0x48, ptr, 1, rd, count);
        REQUIRE(i2c_master_submit(&r.m1, &rt) == CL_OK);
        CHECK(i2c_bus_run_until_idle(&r.bus, 20000));
        CHECK(i2c_master_result(&r.m1) == CL_OK);
        for (unsigned i = 0; i < count; i++) {
            CHECK(rd[i] == model[(reg + i) & 0x0FU]);
        }
        CHECK(memcmp(dev->regs, model, 16) == 0);
        r.log.n = 0;
    }
}

static void test_format_variants(void) {
    i2c_event_t ev;
    char buf[64];
    memset(&ev, 0, sizeof(ev));
    ev.kind = I2C_EV_ADDRESS;
    ev.t_ns = 1234567000ULL;
    ev.value = 0x1A;
    ev.read = true;
    ev.ack = false;
    CHECK(i2c_event_format(&ev, "i2c1", buf, sizeof(buf)) > 0);
    CHECK(strcmp(buf, "1.234567 i2c1 ADDR 1A R NACK") == 0);
    CHECK(i2c_event_format(&ev, "i2c1", buf, 5) == 0);
    CHECK(i2c_event_format(NULL, "i2c1", buf, sizeof(buf)) == 0);
}

void run_i2c_tests(void) {
    RUN(test_write_one_register);
    RUN(test_bit_timing_is_four_ticks_per_bit);
    RUN(test_read_bytes);
    RUN(test_write_then_read_with_repeated_start);
    RUN(test_nack_on_address);
    RUN(test_nack_on_data);
    RUN(test_clock_stretching);
    RUN(test_bus_clear_frees_a_stuck_slave);
    RUN(test_bus_clear_gives_up_after_nine_pulses);
    RUN(test_bus_clear_on_a_free_bus_is_just_a_stop);
    RUN(test_two_masters_one_waits);
    RUN(test_arbitration_lowest_address_wins);
    RUN(test_arbitration_inside_data);
    RUN(test_busy_bus_timeout);
    RUN(test_submit_validation);
    RUN(test_random_register_traffic);
    RUN(test_format_variants);
}
