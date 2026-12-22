/* Draws the wires of the simulated buses as ASCII, straight from the model, so
 * the diagrams in the README are not drawn by hand.
 *
 *   waveforms spi   one byte (0xA5) in each of the four SPI modes
 *   waveforms i2c   one write transaction: START, address, one byte, STOP
 */
#include <stdio.h>
#include <string.h>

#include "canlite/i2c.h"
#include "canlite/spi.h"

#define MAXS 400
#define MAXEV 200

/* Every change of the wires, with its time. The picture is drawn from these on
 * an even time grid, so equal distances in the drawing are equal times. */
typedef struct {
    uint64_t t[MAXEV];
    bool sck[MAXEV];
    bool mosi[MAXEV];
    bool miso[MAXEV];
    bool cs_n[MAXEV];
    unsigned n;
} wave_t;

static char level(bool v) {
    return v ? '-' : '_';
}

static void spi_sink(void *ctx, uint64_t t, bool sck, bool mosi, bool miso, bool cs_n) {
    wave_t *w = (wave_t *)ctx;
    if (w->n < MAXEV) {
        w->t[w->n] = t;
        w->sck[w->n] = sck;
        w->mosi[w->n] = mosi;
        w->miso[w->n] = miso;
        w->cs_n[w->n] = cs_n;
        w->n++;
    }
}

static uint8_t sel(void *ctx) {
    (void)ctx;
    return 0x3C; /* the slave answers 0x3C = 0011 1100 */
}

static uint8_t xfer(void *ctx, uint8_t b) {
    (void)ctx;
    (void)b;
    return 0xFF;
}

static const spi_slave_ops_t k_ops = {sel, xfer, NULL};

/* One character per quarter clock period (step_ns). Each row shows the level of one wire. */
static void print_wave(const wave_t *w, uint64_t step_ns) {
    static const char *const names[4] = {"CS  ", "SCK ", "MOSI", "MISO"};
    const uint64_t end = w->t[w->n - 1U] + 2U * step_ns;
    for (int r = 0; r < 4; r++) {
        (void)printf("  %s ", names[r]);
        unsigned k = 0;
        for (uint64_t t = 0; t < end; t += step_ns) {
            while (k + 1U < w->n && w->t[k + 1U] <= t) {
                k++;
            }
            bool v = true; /* before the first event the wires idle high (SCK is drawn from its
                              first event) */
            if (w->t[0] <= t) {
                v = (r == 0)   ? w->cs_n[k]
                    : (r == 1) ? w->sck[k]
                    : (r == 2) ? w->mosi[k]
                               : w->miso[k];
            } else if (r == 1) {
                v = w->sck[0];
            }
            (void)printf("%c", level(v));
        }
        (void)printf("\n");
    }
}

static void spi_mode(int mode) {
    static spi_bus_t bus;
    static spi_slave_t slave;
    static wave_t w;
    memset(&w, 0, sizeof(w));
    (void)spi_bus_init(&bus, 1000000, (spi_mode_t)mode);
    spi_slave_init(&slave, (spi_mode_t)mode, &k_ops, NULL);
    const int cs = spi_bus_add_slave(&bus, &slave);
    spi_bus_set_wave_sink(&bus, spi_sink, &w);
    const uint8_t tx = 0xA5; /* 1010 0101 */
    uint8_t rx = 0;
    (void)spi_bus_transfer(&bus, cs, &tx, &rx, 1);
    (void)printf("SPI mode %d (CPOL=%d CPHA=%d): master sent 0xA5, slave answered 0x3C, master "
                 "read 0x%02X\n",
                 mode, mode >> 1, mode & 1, rx);
    print_wave(&w, bus.half_period_ns / 2U);
    (void)printf("\n");
}

typedef struct {
    char scl[MAXS + 1];
    char sda[MAXS + 1];
    unsigned n;
} iwave_t;

static bool g_slave_acks = true;

static void i2c_dummy_event(void *ctx, const i2c_event_t *ev) {
    (void)ctx;
    (void)ev;
}

static bool on_addr(void *ctx, bool r) {
    (void)ctx;
    (void)r;
    return g_slave_acks;
}

static const i2c_slave_ops_t k_i2c_ops = {on_addr, NULL, NULL, NULL};

static void i2c_picture(void) {
    static i2c_bus_t bus;
    static i2c_master_t master;
    static i2c_slave_t slave;
    static iwave_t w;
    (void)i2c_bus_init(&bus, 100000);
    i2c_master_init(&master);
    i2c_slave_init(&slave, 0x48, &k_i2c_ops, NULL);
    (void)i2c_bus_add_master(&bus, &master);
    (void)i2c_bus_add_slave(&bus, &slave);
    i2c_bus_set_event_sink(&bus, i2c_dummy_event, NULL);
    const uint8_t data[1] = {0x5A};
    const i2c_txn_t t = {0x48, data, 1, NULL, 0};
    (void)i2c_master_submit(&master, &t);
    for (unsigned i = 0; i < 400U && w.n < MAXS; i++) {
        i2c_bus_tick(&bus);
        w.scl[w.n] = level(bus.scl);
        w.sda[w.n] = level(bus.sda);
        w.n++;
        w.scl[w.n] = w.sda[w.n] = '\0';
        if (!i2c_master_busy(&master) && bus.sda && bus.scl && i > 20U) {
            break;
        }
    }
    (void)printf(
        "I2C write of 0x5A to address 0x48 (one character = one tick, 4 ticks per bit):\n");
    /* A label under every rising edge of SCL: that is where the receiver samples the bit. */
    static const char labels[] = "6543210WA"
                                 "76543210A";
    char mark[MAXS + 1];
    memset(mark, ' ', sizeof(mark));
    mark[w.n] = '\0';
    unsigned bit = 0;
    for (unsigned i = 1; i < w.n && bit < sizeof(labels) - 1U; i++) {
        if (w.scl[i] == '-' && w.scl[i - 1U] == '_') {
            mark[i] = labels[bit];
            bit++;
        }
    }
    (void)printf("  SCL %s\n  SDA %s\n  bit %s\n", w.scl, w.sda, mark);
    (void)printf(
        "      6..0 = address bits, W = write, A = ACK (slave pulls SDA low), 7..0 = data bits\n");
}

int main(int argc, char **argv) {
    const char *what = (argc > 1) ? argv[1] : "spi";
    if (strcmp(what, "spi") == 0) {
        for (int m = 0; m < 4; m++) {
            spi_mode(m);
        }
        return 0;
    }
    if (strcmp(what, "i2c") == 0) {
        i2c_picture();
        return 0;
    }
    (void)fprintf(stderr, "usage: waveforms spi|i2c\n");
    return 1;
}
