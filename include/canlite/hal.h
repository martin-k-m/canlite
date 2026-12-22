/* The hardware layer the drivers talk to. A driver never touches registers or
 * the simulator directly; it calls these function pointers. On a real board you
 * fill them with calls to the chip's I2C or SPI peripheral. In this repo they
 * point at the simulated buses (see canlite/hal_sim.h).
 */
#ifndef CANLITE_HAL_H
#define CANLITE_HAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "canlite/i2c.h"
#include "canlite/status.h"

/* I2C master, non-blocking: submit a transaction, then ask if it is done. */
typedef struct {
    cl_status_t (*submit)(void *ctx, const i2c_txn_t *txn);
    bool (*busy)(void *ctx);
    cl_status_t (*result)(void *ctx);
    void *ctx;
} i2c_hal_t;

/* SPI master, blocking full-duplex: chip select is held for the whole call.
 * tx may be NULL (send 0xFF) and rx may be NULL (ignore the answer). */
typedef struct {
    cl_status_t (*transfer)(void *ctx, const uint8_t *tx, uint8_t *rx, size_t len);
    void *ctx;
} spi_hal_t;

#endif
