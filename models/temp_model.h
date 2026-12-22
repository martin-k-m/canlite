/* A simulated I2C temperature sensor, laid out like the common LM75/TMP102 family:
 *   pointer register selects one of four 16-bit registers
 *     0x00 temperature   read only, 12 bits left-aligned, 0.0625 C per step
 *     0x01 configuration read/write
 *     0x02 T_low         read/write
 *     0x03 T_high        read/write
 *   a write to an unknown pointer value is NACKed.
 * Configuration bits used (in the 16-bit value, high byte first):
 *   bit 8   SD  shutdown: no automatic conversions
 *   bit 15  OS  write 1 in shutdown to start one conversion; reads 0 while busy
 * This is a simplified model written from memory of the register layout of that
 * family. It has not been checked against a real part or datasheet.
 */
#ifndef CANLITE_TEMP_MODEL_H
#define CANLITE_TEMP_MODEL_H

#include <stdbool.h>
#include <stdint.h>

#include "canlite/i2c.h"

#define TEMP_ADDR_DEFAULT 0x48U
#define TEMP_REG_TEMP 0x00U
#define TEMP_REG_CONFIG 0x01U
#define TEMP_REG_TLOW 0x02U
#define TEMP_REG_THIGH 0x03U
#define TEMP_CFG_SD 0x0100U
#define TEMP_CFG_OS 0x8000U
#define TEMP_CFG_RESET 0x60A0U

typedef struct {
    int32_t true_milli_c;   /* what the "world" temperature is, set by the test */
    uint16_t temp_reg;      /* value in the temperature register */
    uint16_t config;
    uint16_t tlow;
    uint16_t thigh;
    uint8_t pointer;
    uint8_t byte_in_reg;    /* 0 = high byte next, 1 = low byte next */
    bool pointer_next;      /* the next write byte is the pointer */
    uint8_t conv_polls;     /* config reads left before a one-shot conversion is done */
    uint8_t conv_polls_set; /* how many config reads a one-shot takes (default 2) */
    bool converting;
    bool lock_config;       /* fault injection: config writes are acknowledged but ignored */
    uint32_t reads;         /* statistics, for tests */
    uint32_t writes;
} temp_model_t;

void temp_model_init(temp_model_t *m, int32_t milli_c);
/* The slave table to attach to the bus. */
const i2c_slave_ops_t *temp_model_ops(void);
/* Change the world temperature. In continuous mode the register follows it. */
void temp_model_set_milli_c(temp_model_t *m, int32_t milli_c);

#endif
