/* Connects the drivers (hal.h) to the simulated buses. */
#ifndef CANLITE_HAL_SIM_H
#define CANLITE_HAL_SIM_H

#include "canlite/hal.h"
#include "canlite/spi.h"

typedef struct {
    spi_bus_t *bus;
    int cs;
} spi_sim_port_t;

/* The returned table points at m, so m must outlive it. */
i2c_hal_t i2c_sim_hal(i2c_master_t *m);
/* The returned table points at port, so port must outlive it. */
spi_hal_t spi_sim_hal(spi_sim_port_t *port);

#endif
