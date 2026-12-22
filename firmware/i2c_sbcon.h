/* A canlite I2C HAL that bit-bangs the SBCon two-wire registers. The sensor
 * driver in drivers/temp_sensor.c runs on top of it unchanged: it only knows
 * the three function pointers in canlite/hal.h.
 */
#ifndef I2C_SBCON_H
#define I2C_SBCON_H

#include "canlite/hal.h"

/* Releases both lines and returns the HAL. submit() does the whole transaction
 * before returning, so busy() is always false. */
i2c_hal_t i2c_sbcon_hal(void);

#endif
