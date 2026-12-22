/* An SPI bus model: one master, up to four slaves, four wires (SCK, MOSI, MISO)
 * plus one chip-select (CS) per slave. The master supports all four SPI modes.
 *
 *   mode  CPOL  CPHA   SCK idles   data is sampled on   data changes on
 *    0     0     0     low         rising edge          falling edge
 *    1     0     1     low         falling edge         rising edge
 *    2     1     0     high        falling edge         rising edge
 *    3     1     1     high        rising edge          falling edge
 *
 * (For CPHA = 0 the first bit is already on the wire when CS falls.)
 * The master and every slave are told their mode separately, so a mismatch
 * (a classic bring-up bug) produces garbage here the way it does on a bench.
 *
 * A transfer is full duplex: for every byte out, one byte comes in. The slave
 * is a state machine fed by wire edges; its behaviour comes from callbacks.
 *
 * Timing rule of the model: at a clock edge, whoever samples sees the level that
 * was on the wire just before the edge, and whoever shifts changes its output just
 * after it. This is what real setup and hold margins give you, and it is why a
 * master and slave that disagree on CPHA read garbage here.
 *
 * Not modelled: setup and hold times, clock jitter, more than one slave
 * driving MISO at once. See docs/LIMITS.md.
 */
#ifndef CANLITE_SPI_H
#define CANLITE_SPI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "canlite/status.h"

#define SPI_MAX_SLAVES 4U

typedef enum { SPI_MODE0 = 0, SPI_MODE1 = 1, SPI_MODE2 = 2, SPI_MODE3 = 3 } spi_mode_t;

typedef struct {
    /* CS fell. Return the first byte the slave sends. */
    uint8_t (*select)(void *ctx);
    /* A whole byte arrived. Return the next byte to send. */
    uint8_t (*transfer)(void *ctx, uint8_t mosi_byte);
    /* CS rose. */
    void (*deselect)(void *ctx);
} spi_slave_ops_t;

typedef struct {
    spi_mode_t mode;
    const spi_slave_ops_t *ops;
    void *ctx;
    /* state, updated by the bus */
    bool selected;
    bool miso; /* the level this slave drives while selected */
    bool sck_prev;
    uint8_t in_shift;
    uint8_t in_bits;
    uint8_t out_byte;
    uint8_t out_idx;
} spi_slave_t;

/* Called after every wire change when set, so a test or a tool can record a waveform. */
typedef void (*spi_wave_fn)(void *ctx, uint64_t t_ns, bool sck, bool mosi, bool miso, bool cs_n);

typedef struct {
    spi_slave_t *slave[SPI_MAX_SLAVES];
    unsigned nslaves;
    spi_mode_t master_mode;
    uint32_t half_period_ns;
    uint64_t now_ns;
    bool sck;
    bool mosi;
    bool mosi_prev; /* MOSI as it was before the latest step: what a sampling edge sees */
    bool miso;
    bool cs_n[SPI_MAX_SLAVES];
    spi_wave_fn on_wave;
    void *wave_ctx;
} spi_bus_t;

/* clock_hz 1000 to 50000000. */
cl_status_t spi_bus_init(spi_bus_t *bus, uint32_t clock_hz, spi_mode_t master_mode);
void spi_bus_set_wave_sink(spi_bus_t *bus, spi_wave_fn fn, void *ctx);
void spi_slave_init(spi_slave_t *s, spi_mode_t mode, const spi_slave_ops_t *ops, void *ctx);
/* Returns the chip-select number of the new slave, or a negative status. */
int spi_bus_add_slave(spi_bus_t *bus, spi_slave_t *s);

/* Run one transfer with chip-select number `cs` held low for the whole thing.
 * tx may be NULL (the master sends 0xFF) and rx may be NULL (answers ignored). */
cl_status_t spi_bus_transfer(spi_bus_t *bus, int cs, const uint8_t *tx, uint8_t *rx, size_t len);

#endif
