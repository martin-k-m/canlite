/* Driver for the temperature sensor modelled in models/temp_model.h.
 *
 * Written the way firmware is written:
 *   - no heap, no globals: everything lives in the ts_t you give it
 *   - never blocks: you call ts_poll() from your main loop and it advances one
 *     step per call
 *   - an explicit state machine, one enum value per thing it can be waiting for
 *   - every function that can fail returns a status code, and bus errors are
 *     retried a bounded number of times, then reported
 *
 * Use:
 *   ts_init(&ts, &hal, 0x48);          // starts the bring-up sequence
 *   while (ts_poll(&ts) == CL_AGAIN) { run the bus / do other work }
 *   ts_start_read(&ts);
 *   while (ts_poll(&ts) == CL_AGAIN) { ... }
 *   ts_take(&ts, &milli_c);
 */
#ifndef CANLITE_TEMP_SENSOR_H
#define CANLITE_TEMP_SENSOR_H

#include <stdbool.h>
#include <stdint.h>

#include "canlite/hal.h"

#define TS_MAX_RETRIES 3U

typedef enum {
    TS_UNINIT = 0,
    TS_PROBE,        /* reading the config register to see if anybody answers */
    TS_WRITE_CONFIG, /* writing the config we want */
    TS_VERIFY,       /* reading it back */
    TS_READY,        /* idle, can start a read */
    TS_READ_TEMP,    /* a temperature read is on the bus */
    TS_ERROR         /* gave up: see ts_last_error */
} ts_state_t;

typedef struct {
    i2c_hal_t hal;
    uint8_t addr7;
    ts_state_t state;
    bool in_flight; /* a transaction was submitted and has not been collected yet */
    uint8_t retries;
    uint8_t config_len; /* config register size in bytes: 2 (TMP102) or 1 (TMP105) */
    cl_status_t last_error;
    uint8_t wbuf[3];
    uint8_t rbuf[2];
    bool have_value;
    int32_t milli_c;
} ts_t;

/* Starts the bring-up sequence; call ts_poll() until it stops returning CL_AGAIN. */
cl_status_t ts_init(ts_t *ts, const i2c_hal_t *hal, uint8_t addr7);
/* The same, for a part whose configuration register is one byte wide, such as
 * the TMP105 (the sensor QEMU models). The first config byte means the same
 * thing on both, so only the length of the config transfers differs. */
cl_status_t ts_init_config8(ts_t *ts, const i2c_hal_t *hal, uint8_t addr7);
/* Ask for a new reading. CL_ERR_STATE unless the driver is READY. */
cl_status_t ts_start_read(ts_t *ts);
/* Advance the state machine. CL_AGAIN: still working. CL_OK: idle and healthy.
 * Negative: failed (the same code ts_last_error returns). After a failure call
 * ts_init() again to retry. */
cl_status_t ts_poll(ts_t *ts);
/* Latest reading in milli-degrees Celsius. CL_AGAIN if none is waiting. */
cl_status_t ts_take(ts_t *ts, int32_t *milli_c);
cl_status_t ts_last_error(const ts_t *ts);
ts_state_t ts_state(const ts_t *ts);

/* Pure helper, exposed for tests: 16-bit register value to milli-degrees. */
cl_status_t ts_decode(uint8_t hi, uint8_t lo, int32_t *milli_c);

#endif
