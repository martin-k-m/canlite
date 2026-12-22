#include <string.h>

#include "canlite/hal_sim.h"
#include "flash_model.h"
#include "minitest.h"
#include "spi_flash.h"
#include "temp_model.h"
#include "temp_sensor.h"
#include "tests.h"

/* ============================================================ temperature */

typedef struct {
    i2c_bus_t bus;
    i2c_master_t master;
    i2c_slave_t slave;
    temp_model_t model;
    i2c_hal_t hal;
} ts_rig_t;

static void ts_rig_init(ts_rig_t *r, int32_t milli_c, uint8_t addr) {
    memset(r, 0, sizeof(*r));
    REQUIRE(i2c_bus_init(&r->bus, 400000) == CL_OK);
    i2c_master_init(&r->master);
    temp_model_init(&r->model, milli_c);
    i2c_slave_init(&r->slave, addr, temp_model_ops(), &r->model);
    CHECK(i2c_bus_add_master(&r->bus, &r->master) == CL_OK);
    CHECK(i2c_bus_add_slave(&r->bus, &r->slave) == CL_OK);
    r->hal = i2c_sim_hal(&r->master);
}

/* The main loop of a tiny firmware: one bus tick, then one driver poll. */
static cl_status_t ts_run(ts_rig_t *r, ts_t *ts, uint32_t max_ticks) {
    for (uint32_t i = 0; i < max_ticks; i++) {
        i2c_bus_tick(&r->bus);
        cl_status_t st = ts_poll(ts);
        if (st != CL_AGAIN) {
            return st;
        }
    }
    return CL_AGAIN;
}

static void test_ts_decode(void) {
    int32_t v = 0;
    CHECK(ts_decode(0x19, 0x00, &v) == CL_OK && v == 25000);
    CHECK(ts_decode(0xE7, 0x00, &v) == CL_OK && v == -25000);
    CHECK(ts_decode(0x00, 0x00, &v) == CL_OK && v == 0);
    CHECK(ts_decode(0x00, 0x10, &v) == CL_OK && v == 62); /* one step = 62.5 mC, truncated */
    CHECK(ts_decode(0x7F, 0xF0, &v) == CL_OK && v == 127937);
    CHECK(ts_decode(0x80, 0x00, &v) == CL_OK && v == -128000);
    CHECK(ts_decode(0xFF, 0xF0, &v) == CL_OK &&
          v == -62); /* -1 step = -62.5 mC, truncated toward zero */
    CHECK(ts_decode(0x19, 0x01, &v) == CL_ERR_DEVICE);
    CHECK(ts_decode(0x19, 0x00, NULL) == CL_ERR_ARG);
}

static void test_ts_bringup_and_read(void) {
    static ts_rig_t r;
    static ts_t ts;
    ts_rig_init(&r, 21500, 0x48);
    CHECK(ts_state(&ts) == TS_UNINIT);
    CHECK(ts_poll(&ts) == CL_ERR_STATE);
    REQUIRE(ts_init(&ts, &r.hal, 0x48) == CL_OK);
    CHECK(ts_start_read(&ts) == CL_ERR_STATE); /* not ready yet */
    REQUIRE(ts_run(&r, &ts, 20000) == CL_OK);
    CHECK(ts_state(&ts) == TS_READY);
    CHECK(r.model.config == 0x60A0);
    int32_t mc = 0;
    CHECK(ts_take(&ts, &mc) == CL_AGAIN); /* nothing read yet */
    REQUIRE(ts_start_read(&ts) == CL_OK);
    REQUIRE(ts_run(&r, &ts, 20000) == CL_OK);
    CHECK(ts_take(&ts, &mc) == CL_OK);
    CHECK(mc == 21500);
    CHECK(ts_take(&ts, &mc) == CL_AGAIN); /* taken once */
    /* the world changes, the next read sees it */
    temp_model_set_milli_c(&r.model, -12345);
    REQUIRE(ts_start_read(&ts) == CL_OK);
    REQUIRE(ts_run(&r, &ts, 20000) == CL_OK);
    CHECK(ts_take(&ts, &mc) == CL_OK);
    CHECK(mc >= -12345 - 31 && mc <= -12345 + 31);
}

static void test_ts_accuracy_over_range(void) {
    static ts_rig_t r;
    static ts_t ts;
    ts_rig_init(&r, 0, 0x48);
    REQUIRE(ts_init(&ts, &r.hal, 0x48) == CL_OK);
    REQUIRE(ts_run(&r, &ts, 20000) == CL_OK);
    for (int32_t t = -40000; t <= 125000; t += 1337) {
        temp_model_set_milli_c(&r.model, t);
        REQUIRE(ts_start_read(&ts) == CL_OK);
        REQUIRE(ts_run(&r, &ts, 20000) == CL_OK);
        int32_t mc = 0;
        REQUIRE(ts_take(&ts, &mc) == CL_OK);
        const int32_t err = (mc > t) ? mc - t : t - mc;
        CHECK(err <= 32); /* half a step (31.25 mC) plus the truncation of the decode */
    }
}

static void test_ts_device_absent(void) {
    static ts_rig_t r;
    static ts_t ts;
    ts_rig_init(&r, 20000, 0x49); /* the sensor sits at 0x49 but the driver asks 0x48 */
    REQUIRE(ts_init(&ts, &r.hal, 0x48) == CL_OK);
    CHECK(ts_run(&r, &ts, 20000) == CL_ERR_NACK_ADDR);
    CHECK(ts_state(&ts) == TS_ERROR);
    CHECK(ts_last_error(&ts) == CL_ERR_NACK_ADDR);
    CHECK(ts_poll(&ts) == CL_ERR_NACK_ADDR); /* stays failed until ts_init is called again */
    CHECK(ts_start_read(&ts) == CL_ERR_STATE);
    /* init again with the right address works */
    REQUIRE(ts_init(&ts, &r.hal, 0x49) == CL_OK);
    CHECK(ts_run(&r, &ts, 20000) == CL_OK);
}

static void test_ts_config_does_not_stick(void) {
    static ts_rig_t r;
    static ts_t ts;
    ts_rig_init(&r, 20000, 0x48);
    r.model.lock_config = true;
    r.model.config = 0x0000; /* some other value than we want */
    REQUIRE(ts_init(&ts, &r.hal, 0x48) == CL_OK);
    CHECK(ts_run(&r, &ts, 20000) == CL_ERR_DEVICE);
}

/* A wrapper HAL that makes the first N results come back as a bus error. */
typedef struct {
    i2c_hal_t inner;
    unsigned fail_count;
    cl_status_t error;
} flaky_t;

static cl_status_t flaky_result(void *ctx) {
    flaky_t *f = (flaky_t *)ctx;
    cl_status_t real = f->inner.result(f->inner.ctx);
    if (f->fail_count > 0U) {
        f->fail_count--;
        return f->error;
    }
    return real;
}

static cl_status_t flaky_submit(void *ctx, const i2c_txn_t *t) {
    flaky_t *f = (flaky_t *)ctx;
    return f->inner.submit(f->inner.ctx, t);
}

static bool flaky_busy(void *ctx) {
    flaky_t *f = (flaky_t *)ctx;
    return f->inner.busy(f->inner.ctx);
}

static void test_ts_retries_then_gives_up(void) {
    static ts_rig_t r;
    static ts_t ts;
    static flaky_t fl;
    ts_rig_init(&r, 20000, 0x48);
    fl.inner = r.hal;
    fl.error = CL_ERR_ARB_LOST;
    i2c_hal_t hal = {flaky_submit, flaky_busy, flaky_result, &fl};

    fl.fail_count = TS_MAX_RETRIES; /* three failures in a row are survived */
    REQUIRE(ts_init(&ts, &hal, 0x48) == CL_OK);
    CHECK(ts_run(&r, &ts, 40000) == CL_OK);

    fl.fail_count = TS_MAX_RETRIES + 1U; /* a fourth one is too many */
    REQUIRE(ts_init(&ts, &hal, 0x48) == CL_OK);
    CHECK(ts_run(&r, &ts, 40000) == CL_ERR_ARB_LOST);

    fl.error = CL_ERR_TIMEOUT;
    fl.fail_count = 1;
    REQUIRE(ts_init(&ts, &hal, 0x48) == CL_OK);
    CHECK(ts_run(&r, &ts, 40000) == CL_OK);
}

static void test_ts_with_stretching_sensor(void) {
    static ts_rig_t r;
    static ts_t ts;
    ts_rig_init(&r, 30000, 0x48);
    r.slave.stretch_ticks = 25;
    REQUIRE(ts_init(&ts, &r.hal, 0x48) == CL_OK);
    CHECK(ts_run(&r, &ts, 50000) == CL_OK);
    REQUIRE(ts_start_read(&ts) == CL_OK);
    CHECK(ts_run(&r, &ts, 50000) == CL_OK);
    int32_t mc = 0;
    CHECK(ts_take(&ts, &mc) == CL_OK && mc == 30000);
}

static void test_ts_argument_checks(void) {
    ts_t ts;
    i2c_hal_t hal;
    memset(&hal, 0, sizeof(hal));
    CHECK(ts_init(NULL, &hal, 0x48) == CL_ERR_ARG);
    CHECK(ts_init(&ts, NULL, 0x48) == CL_ERR_ARG);
    CHECK(ts_init(&ts, &hal, 0x48) == CL_ERR_ARG); /* function pointers missing */
    ts_rig_t r;
    ts_rig_init(&r, 0, 0x48);
    CHECK(ts_init(&ts, &r.hal, 0x80) == CL_ERR_RANGE);
    CHECK(ts_start_read(NULL) == CL_ERR_ARG);
    int32_t v;
    CHECK(ts_take(NULL, &v) == CL_ERR_ARG);
    CHECK(ts_poll(NULL) == CL_ERR_ARG);
}

/* The model on its own: shutdown mode with one-shot conversion. */
static void test_temp_model_one_shot(void) {
    static ts_rig_t r;
    ts_rig_init(&r, 25000, 0x48);
    const uint8_t cfg_sd[] = {TEMP_REG_CONFIG, 0x01, 0xA0}; /* SD = 1 */
    i2c_txn_t t = {0x48, cfg_sd, 3, NULL, 0};
    REQUIRE(i2c_master_submit(&r.master, &t) == CL_OK);
    CHECK(i2c_bus_run_until_idle(&r.bus, 5000));
    temp_model_set_milli_c(&r.model, 50000); /* in shutdown the register does not follow */
    CHECK(r.model.temp_reg == 0x1900);
    const uint8_t start[] = {TEMP_REG_CONFIG, 0x81, 0xA0}; /* SD = 1, OS = 1 */
    t.wbuf = start;
    REQUIRE(i2c_master_submit(&r.master, &t) == CL_OK);
    CHECK(i2c_bus_run_until_idle(&r.bus, 5000));
    CHECK(r.model.converting);
    uint8_t rd[2];
    const uint8_t ptr[] = {TEMP_REG_CONFIG};
    i2c_txn_t rt = {0x48, ptr, 1, rd, 2};
    REQUIRE(i2c_master_submit(&r.master, &rt) == CL_OK);
    CHECK(i2c_bus_run_until_idle(&r.bus, 5000));
    CHECK((rd[0] & 0x80) == 0); /* OS reads 0 while converting */
    REQUIRE(i2c_master_submit(&r.master, &rt) == CL_OK);
    CHECK(i2c_bus_run_until_idle(&r.bus, 5000));
    CHECK((rd[0] & 0x80) != 0);        /* now done */
    CHECK(r.model.temp_reg == 0x3200); /* 50 C */
    /* writing an unknown pointer is NACKed */
    const uint8_t bad[] = {0x07};
    i2c_txn_t bt = {0x48, bad, 1, NULL, 0};
    REQUIRE(i2c_master_submit(&r.master, &bt) == CL_OK);
    CHECK(i2c_bus_run_until_idle(&r.bus, 5000));
    CHECK(i2c_master_result(&r.master) == CL_ERR_NACK_DATA);
    /* the temperature register is read only */
    const uint8_t wr[] = {TEMP_REG_TEMP, 0x12, 0x34};
    bt.wbuf = wr;
    bt.wlen = 3;
    REQUIRE(i2c_master_submit(&r.master, &bt) == CL_OK);
    CHECK(i2c_bus_run_until_idle(&r.bus, 5000));
    CHECK(i2c_master_result(&r.master) == CL_ERR_NACK_DATA);
    CHECK(r.model.temp_reg == 0x3200);
}

/* =================================================================== flash */

typedef struct {
    spi_bus_t bus;
    spi_slave_t slave;
    flash_model_t model;
    spi_sim_port_t port;
    spi_hal_t hal;
    flash_drv_t drv;
} fl_rig_t;

static void fl_rig_init(fl_rig_t *r, spi_mode_t mode) {
    memset(r, 0, sizeof(*r));
    REQUIRE(spi_bus_init(&r->bus, 4000000, mode) == CL_OK);
    flash_model_init(&r->model);
    spi_slave_init(&r->slave, mode, flash_model_ops(), &r->model);
    r->port.bus = &r->bus;
    r->port.cs = spi_bus_add_slave(&r->bus, &r->slave);
    r->hal = spi_sim_hal(&r->port);
}

static cl_status_t fl_run(flash_drv_t *d, unsigned max_polls) {
    for (unsigned i = 0; i < max_polls; i++) {
        cl_status_t st = flash_drv_poll(d);
        if (st != CL_AGAIN) {
            return st;
        }
    }
    return CL_AGAIN;
}

static void test_flash_init_and_id(void) {
    static fl_rig_t r;
    for (int mode = 0; mode < 4; mode++) {
        fl_rig_init(&r, (spi_mode_t)mode);
        CHECK(flash_drv_init(&r.drv, &r.hal) == CL_OK);
        CHECK(flash_drv_state(&r.drv) == FD_IDLE);
    }
    /* a bus with a slave that answers all ones (nothing there) is not flash */
    static spi_bus_t bus;
    static spi_slave_t empty;
    static spi_sim_port_t port;
    REQUIRE(spi_bus_init(&bus, 1000000, SPI_MODE0) == CL_OK);
    spi_slave_init(&empty, SPI_MODE0, NULL, NULL);
    port.bus = &bus;
    port.cs = spi_bus_add_slave(&bus, &empty);
    spi_hal_t hal = spi_sim_hal(&port);
    flash_drv_t d;
    CHECK(flash_drv_init(&d, &hal) == CL_ERR_DEVICE);
    uint8_t b[4];
    CHECK(flash_drv_read(&d, 0, b, 4) == CL_ERR_STATE);
}

static void test_flash_program_and_read_back(void) {
    static fl_rig_t r;
    static uint8_t data[300];
    static uint8_t back[300];
    fl_rig_init(&r, SPI_MODE0);
    REQUIRE(flash_drv_init(&r.drv, &r.hal) == CL_OK);
    REQUIRE(flash_drv_read(&r.drv, 0x100, back, 16) == CL_OK);
    for (unsigned i = 0; i < 16; i++) {
        CHECK(back[i] == 0xFF); /* erased */
    }
    for (unsigned i = 0; i < sizeof(data); i++) {
        data[i] = (uint8_t)(i * 3U + 1U);
    }
    /* 10 bytes inside one page */
    REQUIRE(flash_drv_start_program(&r.drv, 0x123, data, 10) == CL_OK);
    CHECK(flash_drv_busy(&r.drv));
    CHECK(flash_drv_read(&r.drv, 0, back, 4) == CL_ERR_BUSY);
    CHECK(flash_drv_start_erase_sector(&r.drv, 0) == CL_ERR_BUSY);
    CHECK(fl_run(&r.drv, 100) == CL_OK);
    CHECK(!flash_drv_busy(&r.drv));
    REQUIRE(flash_drv_read(&r.drv, 0x123, back, 10) == CL_OK);
    CHECK(memcmp(back, data, 10) == 0);
    CHECK(r.model.programs == 1);
    /* 300 bytes starting 16 bytes before a page end: touches three pages */
    REQUIRE(flash_drv_start_program(&r.drv, 0x2F0, data, 300) == CL_OK);
    CHECK(fl_run(&r.drv, 200) == CL_OK);
    REQUIRE(flash_drv_read(&r.drv, 0x2F0, back, 300) == CL_OK);
    CHECK(memcmp(back, data, 300) == 0);
    CHECK(r.model.programs == 1 + 3);
    CHECK(r.model.wel == false); /* the write-enable latch closes after each job */
}

static void test_flash_program_can_only_clear_bits(void) {
    static fl_rig_t r;
    fl_rig_init(&r, SPI_MODE3);
    REQUIRE(flash_drv_init(&r.drv, &r.hal) == CL_OK);
    const uint8_t first[] = {0xF0, 0x0F};
    const uint8_t second[] = {0x3C, 0xFF};
    REQUIRE(flash_drv_start_program(&r.drv, 0x40, first, 2) == CL_OK);
    CHECK(fl_run(&r.drv, 50) == CL_OK);
    REQUIRE(flash_drv_start_program(&r.drv, 0x40, second, 2) == CL_OK);
    CHECK(fl_run(&r.drv, 50) == CL_OK);
    uint8_t back[2];
    REQUIRE(flash_drv_read(&r.drv, 0x40, back, 2) == CL_OK);
    CHECK(back[0] == (0xF0 & 0x3C) && back[1] == (0x0F & 0xFF)); /* old AND new */
}

static void test_flash_erase_sector(void) {
    static fl_rig_t r;
    fl_rig_init(&r, SPI_MODE0);
    REQUIRE(flash_drv_init(&r.drv, &r.hal) == CL_OK);
    const uint8_t d[] = {0x00, 0x00, 0x00, 0x00};
    REQUIRE(flash_drv_start_program(&r.drv, 0x0FFE, d, 4) == CL_OK); /* spans the sector border */
    CHECK(fl_run(&r.drv, 50) == CL_OK);
    uint8_t back[4];
    REQUIRE(flash_drv_read(&r.drv, 0x0FFE, back, 4) == CL_OK);
    CHECK(back[0] == 0 && back[3] == 0);
    REQUIRE(flash_drv_start_erase_sector(&r.drv, 0x0123) == CL_OK); /* sector 0 */
    CHECK(fl_run(&r.drv, 50) == CL_OK);
    REQUIRE(flash_drv_read(&r.drv, 0x0FFE, back, 4) == CL_OK);
    CHECK(back[0] == 0xFF && back[1] == 0xFF); /* sector 0 is erased */
    CHECK(back[2] == 0x00 && back[3] == 0x00); /* sector 1 is untouched */
    CHECK(r.model.erases == 1);
}

static void test_flash_busy_chip_ignores_commands(void) {
    static fl_rig_t r;
    fl_rig_init(&r, SPI_MODE0);
    REQUIRE(flash_drv_init(&r.drv, &r.hal) == CL_OK);
    const uint8_t d[] = {0x11, 0x22};
    REQUIRE(flash_drv_start_program(&r.drv, 0, d, 2) == CL_OK);
    /* run just the first three steps: write enable, check, command */
    CHECK(flash_drv_poll(&r.drv) == CL_AGAIN);
    CHECK(flash_drv_poll(&r.drv) == CL_AGAIN);
    CHECK(flash_drv_poll(&r.drv) == CL_AGAIN);
    CHECK(r.model.wip);
    /* a raw read behind the driver's back: the chip is busy and answers nothing useful */
    const uint8_t tx[6] = {FLASH_CMD_READ, 0, 0, 0, 0xFF, 0xFF};
    uint8_t rx[6] = {0};
    CHECK(spi_bus_transfer(&r.bus, r.port.cs, tx, rx, 6) == CL_OK);
    CHECK(r.model.ignored_while_busy == 1);
    CHECK(rx[4] == 0 && rx[5] == 0);
    CHECK(fl_run(&r.drv, 50) == CL_OK);
}

static void test_flash_page_wrap_in_the_model(void) {
    static fl_rig_t r;
    fl_rig_init(&r, SPI_MODE0);
    /* a raw page program of 4 bytes that starts 2 bytes before the end of a page */
    const uint8_t wren[1] = {FLASH_CMD_WREN};
    CHECK(spi_bus_transfer(&r.bus, r.port.cs, wren, NULL, 1) == CL_OK);
    const uint8_t pp[8] = {FLASH_CMD_PP, 0x00, 0x00, 0xFE, 1, 2, 3, 4};
    CHECK(spi_bus_transfer(&r.bus, r.port.cs, pp, NULL, 8) == CL_OK);
    CHECK(r.model.mem[0xFE] == 1 && r.model.mem[0xFF] == 2);
    CHECK(r.model.mem[0x00] == 3 && r.model.mem[0x01] == 4); /* wrapped to the start of the page */
    CHECK(r.model.mem[0x100] == 0xFF);
}

static void test_flash_without_write_enable(void) {
    static fl_rig_t r;
    fl_rig_init(&r, SPI_MODE0);
    const uint8_t pp[6] = {FLASH_CMD_PP, 0, 0, 0, 0x12, 0x34};
    CHECK(spi_bus_transfer(&r.bus, r.port.cs, pp, NULL, 6) == CL_OK);
    CHECK(r.model.rejected_no_wel == 1);
    CHECK(r.model.mem[0] == 0xFF && r.model.programs == 0);
}

static void test_flash_write_protected_and_timeouts(void) {
    static fl_rig_t r;
    fl_rig_init(&r, SPI_MODE0);
    REQUIRE(flash_drv_init(&r.drv, &r.hal) == CL_OK);
    r.model.write_protect = true;
    const uint8_t d[] = {1};
    REQUIRE(flash_drv_start_program(&r.drv, 0, d, 1) == CL_OK);
    CHECK(fl_run(&r.drv, 20) == CL_ERR_DEVICE);
    CHECK(flash_drv_state(&r.drv) == FD_ERROR);
    CHECK(flash_drv_start_program(&r.drv, 0, d, 1) == CL_ERR_STATE);

    fl_rig_init(&r, SPI_MODE0);
    REQUIRE(flash_drv_init(&r.drv, &r.hal) == CL_OK);
    r.model.program_polls =
        250; /* a chip that stays busy longer than the driver is willing to wait */
    REQUIRE(flash_drv_start_program(&r.drv, 0, d, 1) == CL_OK);
    CHECK(fl_run(&r.drv, 400) == CL_ERR_TIMEOUT);
}

static void test_flash_argument_checks(void) {
    static fl_rig_t r;
    fl_rig_init(&r, SPI_MODE0);
    uint8_t b[8];
    CHECK(flash_drv_init(NULL, &r.hal) == CL_ERR_ARG);
    CHECK(flash_drv_init(&r.drv, NULL) == CL_ERR_ARG);
    REQUIRE(flash_drv_init(&r.drv, &r.hal) == CL_OK);
    CHECK(flash_drv_read(&r.drv, FLASH_SIZE, b, 1) == CL_ERR_RANGE);
    CHECK(flash_drv_read(&r.drv, FLASH_SIZE - 1U, b, 2) == CL_ERR_RANGE);
    CHECK(flash_drv_read(&r.drv, 0, b, 0) == CL_ERR_RANGE);
    CHECK(flash_drv_read(&r.drv, 0, NULL, 1) == CL_ERR_ARG);
    CHECK(flash_drv_start_program(&r.drv, 0, b, 0) == CL_ERR_RANGE);
    CHECK(flash_drv_start_program(&r.drv, FLASH_SIZE - 1U, b, 2) == CL_ERR_RANGE);
    CHECK(flash_drv_start_erase_sector(&r.drv, FLASH_SIZE) == CL_ERR_RANGE);
    CHECK(flash_drv_poll(&r.drv) == CL_OK); /* idle */
    /* a read of the very end of the chip works */
    CHECK(flash_drv_read(&r.drv, FLASH_SIZE - 3U, b, 3) == CL_OK);
    /* a long read crosses several chunks */
    static uint8_t big[1000];
    CHECK(flash_drv_read(&r.drv, 100, big, sizeof(big)) == CL_OK);
    CHECK(big[0] == 0xFF && big[999] == 0xFF);
}

void run_driver_tests(void) {
    RUN(test_ts_decode);
    RUN(test_ts_bringup_and_read);
    RUN(test_ts_accuracy_over_range);
    RUN(test_ts_device_absent);
    RUN(test_ts_config_does_not_stick);
    RUN(test_ts_retries_then_gives_up);
    RUN(test_ts_with_stretching_sensor);
    RUN(test_ts_argument_checks);
    RUN(test_temp_model_one_shot);
    RUN(test_flash_init_and_id);
    RUN(test_flash_program_and_read_back);
    RUN(test_flash_program_can_only_clear_bits);
    RUN(test_flash_erase_sector);
    RUN(test_flash_busy_chip_ignores_commands);
    RUN(test_flash_page_wrap_in_the_model);
    RUN(test_flash_without_write_enable);
    RUN(test_flash_write_protected_and_timeouts);
    RUN(test_flash_argument_checks);
}
