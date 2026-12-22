#include "canlite/hal_sim.h"

static cl_status_t sim_i2c_submit(void *ctx, const i2c_txn_t *txn) {
    return i2c_master_submit((i2c_master_t *)ctx, txn);
}

static bool sim_i2c_busy(void *ctx) {
    return i2c_master_busy((const i2c_master_t *)ctx);
}

static cl_status_t sim_i2c_result(void *ctx) {
    return i2c_master_result((const i2c_master_t *)ctx);
}

static cl_status_t sim_spi_transfer(void *ctx, const uint8_t *tx, uint8_t *rx, size_t len) {
    spi_sim_port_t *p = (spi_sim_port_t *)ctx;
    return spi_bus_transfer(p->bus, p->cs, tx, rx, len);
}

i2c_hal_t i2c_sim_hal(i2c_master_t *m) {
    i2c_hal_t h;
    h.submit = sim_i2c_submit;
    h.busy = sim_i2c_busy;
    h.result = sim_i2c_result;
    h.ctx = m;
    return h;
}

spi_hal_t spi_sim_hal(spi_sim_port_t *port) {
    spi_hal_t h;
    h.transfer = sim_spi_transfer;
    h.ctx = port;
    return h;
}
