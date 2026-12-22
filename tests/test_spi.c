#include <string.h>

#include "canlite/spi.h"
#include "minitest.h"
#include "tests.h"

/* A slave that answers 0x11 first, then the complement of each byte it received. */
typedef struct {
    uint8_t got[16];
    unsigned n;
    unsigned selects;
    unsigned deselects;
} echo_t;

static uint8_t echo_select(void *ctx) {
    echo_t *e = (echo_t *)ctx;
    e->selects++;
    e->n = 0;
    return 0x11;
}

static uint8_t echo_transfer(void *ctx, uint8_t b) {
    echo_t *e = (echo_t *)ctx;
    if (e->n < sizeof(e->got)) {
        e->got[e->n] = b;
    }
    e->n++;
    return (uint8_t)~b;
}

static void echo_deselect(void *ctx) {
    ((echo_t *)ctx)->deselects++;
}

static const spi_slave_ops_t k_echo = {echo_select, echo_transfer, echo_deselect};

static void test_all_four_modes_roundtrip(void) {
    for (int mode = 0; mode < 4; mode++) {
        spi_bus_t bus;
        spi_slave_t s;
        echo_t e;
        memset(&e, 0, sizeof(e));
        REQUIRE(spi_bus_init(&bus, 1000000, (spi_mode_t)mode) == CL_OK);
        spi_slave_init(&s, (spi_mode_t)mode, &k_echo, &e);
        int cs = spi_bus_add_slave(&bus, &s);
        REQUIRE(cs == 0);
        const uint8_t tx[4] = {0xA5, 0x3C, 0x00, 0xFF};
        uint8_t rx[4] = {0};
        CHECK(spi_bus_transfer(&bus, cs, tx, rx, 4) == CL_OK);
        CHECK(memcmp(e.got, tx, 4) == 0);                 /* slave heard the master */
        CHECK(rx[0] == 0x11);                              /* master heard the slave's first byte */
        CHECK(rx[1] == (uint8_t)~0xA5 && rx[2] == (uint8_t)~0x3C && rx[3] == (uint8_t)~0x00);
        CHECK(e.selects == 1 && e.deselects == 1);
        CHECK(bus.sck == (mode >= 2)); /* SCK idles at CPOL */
        CHECK(bus.cs_n[0]);
    }
}

/* Master and slave that disagree on the mode read garbage: a classic bring-up bug.
 * All 12 mismatched pairs must go wrong on at least one wire. */
static void test_any_mode_mismatch_gives_garbage(void) {
    static const uint8_t tx[4] = {0xA5, 0x3C, 0xC3, 0x5A};
    static const uint8_t good[4] = {0x11, 0x5A, 0xC3, 0x3C}; /* 0x11, ~0xA5, ~0x3C, ~0xC3 */
    unsigned bad_pairs = 0;
    for (int m = 0; m < 4; m++) {
        for (int sm = 0; sm < 4; sm++) {
            if (m == sm) {
                continue;
            }
            spi_bus_t bus;
            spi_slave_t s;
            echo_t e;
            memset(&e, 0, sizeof(e));
            REQUIRE(spi_bus_init(&bus, 1000000, (spi_mode_t)m) == CL_OK);
            spi_slave_init(&s, (spi_mode_t)sm, &k_echo, &e);
            int cs = spi_bus_add_slave(&bus, &s);
            uint8_t rx[4] = {0};
            CHECK(spi_bus_transfer(&bus, cs, tx, rx, 4) == CL_OK);
            const bool mosi_ok = (e.n == 4) && memcmp(e.got, tx, 4) == 0;
            const bool miso_ok = memcmp(rx, good, 4) == 0;
            CHECK(!(mosi_ok && miso_ok));
            bad_pairs += (!(mosi_ok && miso_ok)) ? 1U : 0U;
        }
    }
    CHECK(bad_pairs == 12);
}

static void test_timing(void) {
    spi_bus_t bus;
    spi_slave_t s;
    echo_t e;
    memset(&e, 0, sizeof(e));
    REQUIRE(spi_bus_init(&bus, 1000000, SPI_MODE0) == CL_OK);
    CHECK(bus.half_period_ns == 500);
    spi_slave_init(&s, SPI_MODE0, &k_echo, &e);
    int cs = spi_bus_add_slave(&bus, &s);
    const uint8_t tx[2] = {1, 2};
    CHECK(spi_bus_transfer(&bus, cs, tx, NULL, 2) == CL_OK);
    /* half a period before the first clock, 16 bits at 1 MHz = 16 us, half a period after
     * the last clock before CS rises, and half a period after CS rises */
    CHECK(bus.now_ns == 500U + 16U * 1000U + 500U + 500U);
}

static void test_two_slaves_have_own_chip_select(void) {
    spi_bus_t bus;
    spi_slave_t s0;
    spi_slave_t s1;
    echo_t e0;
    echo_t e1;
    memset(&e0, 0, sizeof(e0));
    memset(&e1, 0, sizeof(e1));
    REQUIRE(spi_bus_init(&bus, 2000000, SPI_MODE3) == CL_OK);
    spi_slave_init(&s0, SPI_MODE3, &k_echo, &e0);
    spi_slave_init(&s1, SPI_MODE3, &k_echo, &e1);
    int c0 = spi_bus_add_slave(&bus, &s0);
    int c1 = spi_bus_add_slave(&bus, &s1);
    REQUIRE(c0 == 0 && c1 == 1);
    const uint8_t tx[2] = {0x42, 0x43};
    uint8_t rx[2];
    CHECK(spi_bus_transfer(&bus, c1, tx, rx, 2) == CL_OK);
    CHECK(e1.selects == 1 && e0.selects == 0);
    CHECK(e0.n == 0 && e1.got[0] == 0x42);
    /* nobody selected: the line floats high */
    CHECK(spi_bus_transfer(&bus, c0, NULL, rx, 2) == CL_OK);
    CHECK(e0.got[0] == 0xFF && e0.got[1] == 0xFF); /* NULL tx sends 0xFF */
}

static void test_arguments(void) {
    spi_bus_t bus;
    spi_slave_t s;
    echo_t e;
    memset(&e, 0, sizeof(e));
    CHECK(spi_bus_init(NULL, 1000000, SPI_MODE0) == CL_ERR_ARG);
    CHECK(spi_bus_init(&bus, 10, SPI_MODE0) == CL_ERR_RANGE);
    /* A mode number outside 0..3. volatile and NOLINT because the static analyser
     * rightly dislikes casting 7 to an enum; here it is the point of the test. */
    volatile unsigned bad_mode = 7U;
    // NOLINTBEGIN(clang-analyzer-optin.core.EnumCastOutOfRange)
    const cl_status_t bad = spi_bus_init(&bus, 1000000, (spi_mode_t)bad_mode);
    // NOLINTEND(clang-analyzer-optin.core.EnumCastOutOfRange)
    CHECK(bad == CL_ERR_RANGE);
    REQUIRE(spi_bus_init(&bus, 1000000, SPI_MODE0) == CL_OK);
    uint8_t b[1] = {0};
    CHECK(spi_bus_transfer(&bus, 0, b, b, 1) == CL_ERR_ARG); /* no slave yet */
    spi_slave_init(&s, SPI_MODE0, &k_echo, &e);
    CHECK(spi_bus_add_slave(&bus, &s) == 0);
    CHECK(spi_bus_transfer(&bus, 0, b, b, 0) == CL_ERR_RANGE);
    CHECK(spi_bus_transfer(&bus, -1, b, b, 1) == CL_ERR_ARG);
    spi_slave_t extra[SPI_MAX_SLAVES];
    for (unsigned i = 1; i < SPI_MAX_SLAVES; i++) {
        spi_slave_init(&extra[i], SPI_MODE0, &k_echo, &e);
        CHECK(spi_bus_add_slave(&bus, &extra[i]) == (int)i);
    }
    CHECK(spi_bus_add_slave(&bus, &extra[1]) == (int)CL_ERR_RANGE);
}

/* Record the wires and check the first-bit rule for CPHA = 0 and 1. */
typedef struct {
    bool sck[64];
    bool mosi[64];
    bool miso[64];
    bool cs_n[64];
    unsigned n;
} wave_t;

static void wave_sink(void *ctx, uint64_t t, bool sck, bool mosi, bool miso, bool cs_n) {
    (void)t;
    wave_t *w = (wave_t *)ctx;
    if (w->n < 64U) {
        w->sck[w->n] = sck;
        w->mosi[w->n] = mosi;
        w->miso[w->n] = miso;
        w->cs_n[w->n] = cs_n;
        w->n++;
    }
}

static void test_first_bit_timing_cpha0_vs_cpha1(void) {
    for (int mode = 0; mode < 2; mode++) {
        spi_bus_t bus;
        spi_slave_t s;
        echo_t e;
        wave_t w;
        memset(&e, 0, sizeof(e));
        memset(&w, 0, sizeof(w));
        REQUIRE(spi_bus_init(&bus, 1000000, (spi_mode_t)mode) == CL_OK);
        spi_bus_set_wave_sink(&bus, wave_sink, &w);
        spi_slave_init(&s, (spi_mode_t)mode, &k_echo, &e);
        int cs = spi_bus_add_slave(&bus, &s);
        const uint8_t tx[1] = {0x80};
        CHECK(spi_bus_transfer(&bus, cs, tx, NULL, 1) == CL_OK);
        REQUIRE(w.n >= 3);
        /* sample 0: CS falls. In mode 0 the slave shows its first bit (0x11 = 0001 0001, top
         * bit 0) right away; the master already drives MOSI before the first clock edge in
         * mode 0 but not in mode 1. */
        CHECK(!w.cs_n[0]);
        CHECK(!w.sck[0]);
        if (mode == 0) {
            CHECK(w.mosi[1] == true); /* data (bit 7 of 0x80) is out before the first rising edge */
            CHECK(w.sck[2] == true);  /* then SCK rises */
        } else {
            CHECK(w.sck[1] == true);  /* SCK rises first (leading edge) ... */
            CHECK(w.mosi[1] == true); /* ... and the data changes on that same edge */
        }
    }
}

void run_spi_tests(void) {
    RUN(test_all_four_modes_roundtrip);
    RUN(test_any_mode_mismatch_gives_garbage);
    RUN(test_timing);
    RUN(test_two_slaves_have_own_chip_select);
    RUN(test_arguments);
    RUN(test_first_bit_timing_cpha0_vs_cpha1);
}
