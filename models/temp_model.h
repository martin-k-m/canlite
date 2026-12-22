/* A simulated I2C temperature sensor, laid out like the TI TMP102 (checked against
 * datasheet SBOS397I, Rev. I, June 2024: sections 6.3.5, 6.4, 6.5, tables 6-7 to 6-16):
 *   pointer register selects one of four 16-bit registers
 *     0x00 temperature   read only, 12 bits left-aligned, 0.0625 C per step
 *     0x01 configuration read/write
 *     0x02 T_low         read/write
 *     0x03 T_high        read/write
 *   a write to an unknown pointer value is NACKed.
 * Configuration register (16 bits, high byte first), as in tables 6-10 and 6-11:
 *   bit 15 OS, 14..13 R1 R0 (read only, always 11), 12..11 F1 F0 (fault queue),
 *   10 POL, 9 TM, 8 SD, 7..6 CR1 CR0 (stored, no timing effect), 5 AL (read only),
 *   4 EM (extended 13-bit mode), 3..0 always 0. Reset value 0x60A0.
 * Modelled from the datasheet: the read-only bits, the 12-bit and the extended
 * 13-bit temperature format (table 6-8 and 6-9, bit 0 of the low byte reads 1 in
 * extended mode), the limit registers in the same format, one-shot, the
 * comparator mode and the interrupt mode of the ALERT output with the fault
 * queue (1, 2, 4 or 6 consecutive conversions).
 * Not modelled: conversion timing (a "conversion" is one call to
 * temp_model_set_milli_c, temp_model_convert or a one-shot poll), the SMBus alert
 * response, the general-call reset, the 30 ms bus timeout, the supply or any
 * analogue behaviour. Where the datasheet is silent (what happens on a write to
 * the read-only temperature register, a read past two bytes, a pointer above 3)
 * the model makes a choice and the tests say so.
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
#define TEMP_CFG_RES 0x6000U /* R1 R0, read only, always 11 */
#define TEMP_CFG_F 0x1800U   /* F1 F0 */
#define TEMP_CFG_POL 0x0400U
#define TEMP_CFG_TM 0x0200U
#define TEMP_CFG_AL 0x0020U /* read only */
#define TEMP_CFG_EM 0x0010U
#define TEMP_CFG_WRITABLE 0x9FD0U
#define TEMP_CFG_RESET 0x60A0U

typedef struct {
    int32_t true_milli_c; /* what the "world" temperature is, set by the test */
    uint16_t temp_reg;    /* value in the temperature register */
    uint16_t config;
    uint16_t tlow;
    uint16_t thigh;
    int32_t last_milli_c; /* the temperature at the last conversion */
    uint8_t high_faults;  /* consecutive conversions at or above T_high */
    uint8_t low_faults;   /* consecutive conversions below T_low */
    bool comp_active;     /* comparator-mode alert state (this is what AL shows) */
    bool int_active;      /* interrupt-mode alert state */
    bool int_wait_low;    /* interrupt mode: the next alert is for T_low */
    uint8_t pointer;
    uint8_t byte_in_reg;    /* 0 = high byte next, 1 = low byte next */
    bool pointer_next;      /* the next write byte is the pointer */
    uint8_t conv_polls;     /* config reads left before a one-shot conversion is done */
    uint8_t conv_polls_set; /* how many config reads a one-shot takes (default 2) */
    bool converting;
    bool lock_config; /* fault injection: config writes are acknowledged but ignored */
    uint32_t reads;   /* statistics, for tests */
    uint32_t writes;
} temp_model_t;

void temp_model_init(temp_model_t *m, int32_t milli_c);
/* The slave table to attach to the bus. */
const i2c_slave_ops_t *temp_model_ops(void);
/* Change the world temperature. In continuous mode the register follows it. */
void temp_model_set_milli_c(temp_model_t *m, int32_t milli_c);
/* Run one more conversion at the current world temperature (counts for the fault queue). */
void temp_model_convert(temp_model_t *m);
/* The level of the ALERT pin: true = high. Active low unless POL = 1. */
bool temp_model_alert_pin(const temp_model_t *m);

#endif
