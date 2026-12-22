#include "temp_sensor.h"

#include <string.h>

#include "temp_model.h"

/* The config we want: continuous conversion (SD = 0), the reset default otherwise. */
#define WANT_CONFIG_HI 0x60U
#define WANT_CONFIG_LO 0xA0U

cl_status_t ts_decode(uint8_t hi, uint8_t lo, int32_t *milli_c) {
    if (milli_c == NULL) {
        return CL_ERR_ARG;
    }
    if ((lo & 0x0FU) != 0U) {
        return CL_ERR_DEVICE; /* 12-bit format has four zero bits at the bottom */
    }
    int32_t raw = (int32_t)(((uint32_t)hi << 4U) | ((uint32_t)lo >> 4U)); /* 0..4095 */
    if (raw >= 2048) {
        raw -= 4096; /* two's complement */
    }
    *milli_c = (raw * 125) / 2; /* 0.0625 C = 62.5 mC per step */
    return CL_OK;
}

/* Put one transaction on the bus. */
static cl_status_t send(ts_t *ts, const i2c_txn_t *t) {
    cl_status_t st = ts->hal.submit(ts->hal.ctx, t);
    if (st == CL_OK) {
        ts->in_flight = true;
    }
    return st;
}

static cl_status_t submit_read_reg(ts_t *ts, uint8_t reg, size_t len) {
    ts->wbuf[0] = reg;
    i2c_txn_t t;
    t.addr7 = ts->addr7;
    t.wbuf = ts->wbuf;
    t.wlen = 1U;
    t.rbuf = ts->rbuf;
    t.rlen = len;
    return send(ts, &t);
}

static cl_status_t submit_write_config(ts_t *ts) {
    ts->wbuf[0] = TEMP_REG_CONFIG;
    ts->wbuf[1] = WANT_CONFIG_HI;
    ts->wbuf[2] = WANT_CONFIG_LO;
    i2c_txn_t t;
    t.addr7 = ts->addr7;
    t.wbuf = ts->wbuf;
    t.wlen = 1U + (size_t)ts->config_len;
    t.rbuf = NULL;
    t.rlen = 0U;
    return send(ts, &t);
}

static void fail(ts_t *ts, cl_status_t why) {
    ts->state = TS_ERROR;
    ts->last_error = why;
    ts->in_flight = false;
}

static cl_status_t init_common(ts_t *ts, const i2c_hal_t *hal, uint8_t addr7, uint8_t config_len) {
    if (ts == NULL || hal == NULL || hal->submit == NULL || hal->busy == NULL ||
        hal->result == NULL) {
        return CL_ERR_ARG;
    }
    if (addr7 > 0x7FU) {
        return CL_ERR_RANGE;
    }
    memset(ts, 0, sizeof(*ts));
    ts->hal = *hal;
    ts->addr7 = addr7;
    ts->config_len = config_len;
    ts->state = TS_PROBE;
    return CL_OK;
}

cl_status_t ts_init(ts_t *ts, const i2c_hal_t *hal, uint8_t addr7) {
    return init_common(ts, hal, addr7, 2U);
}

cl_status_t ts_init_config8(ts_t *ts, const i2c_hal_t *hal, uint8_t addr7) {
    return init_common(ts, hal, addr7, 1U);
}

cl_status_t ts_start_read(ts_t *ts) {
    if (ts == NULL) {
        return CL_ERR_ARG;
    }
    if (ts->state != TS_READY) {
        return CL_ERR_STATE;
    }
    ts->have_value = false;
    ts->retries = 0U;
    ts->state = TS_READ_TEMP;
    return CL_OK;
}

cl_status_t ts_take(ts_t *ts, int32_t *milli_c) {
    if (ts == NULL || milli_c == NULL) {
        return CL_ERR_ARG;
    }
    if (!ts->have_value) {
        return CL_AGAIN;
    }
    *milli_c = ts->milli_c;
    ts->have_value = false;
    return CL_OK;
}

cl_status_t ts_last_error(const ts_t *ts) {
    return ts->last_error;
}

ts_state_t ts_state(const ts_t *ts) {
    return ts->state;
}

/* Called when a submitted transaction has finished. Decide what to do next. */
static void on_result(ts_t *ts, cl_status_t result) {
    ts->in_flight = false;
    if (result == CL_ERR_ARB_LOST || result == CL_ERR_TIMEOUT || result == CL_ERR_BUSY) {
        /* The bus was busy or a clock stretched too long: try the same step again. */
        if (ts->retries < TS_MAX_RETRIES) {
            ts->retries++;
            return;
        }
        fail(ts, result);
        return;
    }
    if (result != CL_OK) {
        fail(ts, result); /* a NACK is not going to get better by asking again */
        return;
    }
    ts->retries = 0U;
    switch (ts->state) {
    case TS_PROBE:
        ts->state = TS_WRITE_CONFIG;
        break;
    case TS_WRITE_CONFIG:
        ts->state = TS_VERIFY;
        break;
    case TS_VERIFY:
        if (ts->rbuf[0] == WANT_CONFIG_HI &&
            (ts->config_len == 1U || ts->rbuf[1] == WANT_CONFIG_LO)) {
            ts->state = TS_READY;
        } else {
            fail(ts, CL_ERR_DEVICE); /* it did not keep what we wrote */
        }
        break;
    case TS_READ_TEMP: {
        int32_t v = 0;
        cl_status_t st = ts_decode(ts->rbuf[0], ts->rbuf[1], &v);
        if (st != CL_OK) {
            fail(ts, st);
            break;
        }
        ts->milli_c = v;
        ts->have_value = true;
        ts->state = TS_READY;
        break;
    }
    case TS_UNINIT:
    case TS_READY:
    case TS_ERROR:
        break;
    }
}

cl_status_t ts_poll(ts_t *ts) {
    if (ts == NULL) {
        return CL_ERR_ARG;
    }
    if (ts->state == TS_ERROR) {
        return ts->last_error;
    }
    if (ts->state == TS_UNINIT) {
        return CL_ERR_STATE;
    }
    if (ts->in_flight) {
        if (ts->hal.busy(ts->hal.ctx)) {
            return CL_AGAIN;
        }
        on_result(ts, ts->hal.result(ts->hal.ctx));
        if (ts->state == TS_ERROR) {
            return ts->last_error;
        }
    }
    /* Put the next transaction for the current state on the bus. */
    cl_status_t st = CL_OK;
    switch (ts->state) {
    case TS_PROBE:
    case TS_VERIFY:
        st = submit_read_reg(ts, TEMP_REG_CONFIG, ts->config_len);
        break;
    case TS_WRITE_CONFIG:
        st = submit_write_config(ts);
        break;
    case TS_READ_TEMP:
        st = submit_read_reg(ts, TEMP_REG_TEMP, 2U);
        break;
    case TS_READY:
        return CL_OK;
    case TS_UNINIT:
    case TS_ERROR:
        return CL_ERR_STATE;
    }
    if (st == CL_ERR_BUSY) {
        return CL_AGAIN; /* the master is still finishing something else */
    }
    if (st != CL_OK) {
        fail(ts, st);
        return st;
    }
    return CL_AGAIN;
}
