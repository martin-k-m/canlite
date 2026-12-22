#include "temp_model.h"

/* Round to the nearest 0.0625 C step and saturate. Normal mode is 12 bits
 * (-128 C to +127.9375 C), extended mode is 13 bits (-256 C to +255.9375 C). */
static int32_t to_steps(int32_t milli_c, bool extended) {
    int32_t steps = (milli_c >= 0) ? (milli_c * 2 + 62) / 125 : -((-milli_c * 2 + 62) / 125);
    const int32_t hi = extended ? 4095 : 2047;
    const int32_t lo = extended ? -4096 : -2048;
    if (steps > hi) {
        steps = hi;
    }
    if (steps < lo) {
        steps = lo;
    }
    return steps;
}

/* Table 6-8 and 6-9: 12-bit value left-aligned in 16 bits; in extended mode a
 * 13-bit value shifted by 3 and the last bit reads 1. */
static uint16_t encode_temp(int32_t milli_c, bool extended) {
    const int32_t steps = to_steps(milli_c, extended);
    if (extended) {
        return (uint16_t)((((uint32_t)steps & 0x1FFFU) << 3U) | 1U);
    }
    return (uint16_t)(((uint32_t)steps & 0x0FFFU) << 4U);
}

/* A register value in the format now in force, as steps of 0.0625 C. */
static int32_t decode_steps(uint16_t raw, bool extended) {
    const int16_t s = (int16_t)raw; /* two's complement on every target we build for */
    return extended ? (int32_t)(s >> 3) : (int32_t)(s >> 4);
}

static bool extended_mode(const temp_model_t *m) {
    return (m->config & TEMP_CFG_EM) != 0U;
}

static uint8_t fault_limit(const temp_model_t *m) {
    static const uint8_t k_faults[4] = {1U, 2U, 4U, 6U}; /* table 6-12 */
    return k_faults[(m->config & TEMP_CFG_F) >> 11U];
}

/* AL (config bit 5) shows the comparator state: 1 until the alert is active, and
 * POL inverts it (section 6.5.3.8). */
static void refresh_al(temp_model_t *m) {
    const bool pol = (m->config & TEMP_CFG_POL) != 0U;
    const bool al = (m->comp_active == pol);
    m->config = (uint16_t)((m->config & (uint16_t)~TEMP_CFG_AL) | (al ? TEMP_CFG_AL : 0U));
}

static void evaluate_alert(temp_model_t *m) {
    const bool em = extended_mode(m);
    const int32_t t = to_steps(m->last_milli_c, em);
    const bool at_or_above_high = t >= decode_steps(m->thigh, em);
    const bool below_low = t < decode_steps(m->tlow, em);
    const uint8_t need = fault_limit(m);
    m->high_faults =
        at_or_above_high ? (uint8_t)((m->high_faults < 255U) ? m->high_faults + 1U : 255U) : 0U;
    m->low_faults = below_low ? (uint8_t)((m->low_faults < 255U) ? m->low_faults + 1U : 255U) : 0U;
    /* comparator mode: active from T_high until T_low, each for N consecutive conversions */
    if (!m->comp_active && m->high_faults >= need) {
        m->comp_active = true;
    } else if (m->comp_active && m->low_faults >= need) {
        m->comp_active = false;
    }
    /* interrupt mode: an alert for T_high, then (after a read clears it) one for
     * T_low, then T_high again (section 6.5.4) */
    if (!m->int_wait_low && m->high_faults >= need) {
        m->int_active = true;
        m->int_wait_low = true;
    } else if (m->int_wait_low && m->low_faults >= need) {
        m->int_active = true;
        m->int_wait_low = false;
    }
    refresh_al(m);
}

/* Put the latest conversion result in the temperature register. */
static void latch(temp_model_t *m) {
    m->last_milli_c = m->true_milli_c;
    m->temp_reg = encode_temp(m->last_milli_c, extended_mode(m));
    evaluate_alert(m);
}

void temp_model_init(temp_model_t *m, int32_t milli_c) {
    m->true_milli_c = milli_c;
    m->config = TEMP_CFG_RESET;
    m->tlow = 0x4B00U;  /* 75 C */
    m->thigh = 0x5000U; /* 80 C */
    m->pointer = TEMP_REG_TEMP;
    m->byte_in_reg = 0U;
    m->pointer_next = false;
    m->conv_polls = 0U;
    m->conv_polls_set = 2U;
    m->converting = false;
    m->lock_config = false;
    m->reads = 0U;
    m->writes = 0U;
    m->high_faults = 0U;
    m->low_faults = 0U;
    m->comp_active = false;
    m->int_active = false;
    m->int_wait_low = false;
    m->last_milli_c = milli_c;
    m->temp_reg = encode_temp(milli_c, false);
    evaluate_alert(m);
    m->high_faults = 0U; /* the power-up conversion does not count toward a later fault */
    m->low_faults = 0U;
}

void temp_model_set_milli_c(temp_model_t *m, int32_t milli_c) {
    m->true_milli_c = milli_c;
    if ((m->config & TEMP_CFG_SD) == 0U) {
        latch(m);
    }
}

void temp_model_convert(temp_model_t *m) {
    if ((m->config & TEMP_CFG_SD) == 0U) {
        latch(m);
    }
}

bool temp_model_alert_pin(const temp_model_t *m) {
    const bool pol = (m->config & TEMP_CFG_POL) != 0U;
    const bool active = ((m->config & TEMP_CFG_TM) != 0U) ? m->int_active : m->comp_active;
    return active ? pol : !pol;
}

static uint16_t *reg_ptr(temp_model_t *m, uint8_t p) {
    switch (p) {
    case TEMP_REG_TEMP:
        return &m->temp_reg;
    case TEMP_REG_CONFIG:
        return &m->config;
    case TEMP_REG_TLOW:
        return &m->tlow;
    case TEMP_REG_THIGH:
        return &m->thigh;
    default:
        return NULL;
    }
}

static bool on_addr(void *ctx, bool is_read) {
    temp_model_t *m = (temp_model_t *)ctx;
    m->byte_in_reg = 0U;
    m->pointer_next = !is_read; /* a write transfer starts with the pointer byte */
    if (is_read) {
        m->int_active = false; /* a read of any register clears the interrupt-mode alert */
    }
    return true;
}

/* Called after every byte written to the configuration register ("all registers
 * are updated byte by byte", 6.5.3): keep the read-only bits, start a one-shot,
 * follow a change of the format, and drop the interrupt alert in shutdown. */
static void settle_config(temp_model_t *m, uint16_t old) {
    m->config = (uint16_t)((m->config & TEMP_CFG_WRITABLE) | TEMP_CFG_RES | (old & TEMP_CFG_AL));
    const bool shutdown = (m->config & TEMP_CFG_SD) != 0U;
    if (shutdown && (m->config & TEMP_CFG_OS) != 0U) {
        m->converting = true; /* one-shot started */
        m->conv_polls = m->conv_polls_set;
    }
    m->config = (uint16_t)(m->config & (uint16_t)~TEMP_CFG_OS);
    if (shutdown) {
        m->int_active = false;
    } else {
        m->last_milli_c = m->true_milli_c; /* continuous mode follows the world */
    }
    m->temp_reg = encode_temp(m->last_milli_c, extended_mode(m));
    refresh_al(m);
}

static bool on_write(void *ctx, uint8_t byte) {
    temp_model_t *m = (temp_model_t *)ctx;
    if (m->pointer_next) {
        if (byte > TEMP_REG_THIGH) {
            return false; /* the datasheet says P7 to P2 must be 0: this model NACKs */
        }
        m->pointer = byte;
        m->pointer_next = false;
        m->byte_in_reg = 0U;
        return true;
    }
    if (m->pointer == TEMP_REG_TEMP) {
        return false; /* read only; the datasheet does not say what the part does */
    }
    uint16_t *r = reg_ptr(m, m->pointer);
    if (r == NULL) {
        return false; /* cannot happen: the pointer is checked when it is written */
    }
    if (m->pointer == TEMP_REG_CONFIG && m->lock_config) {
        m->byte_in_reg = (uint8_t)(m->byte_in_reg ^ 1U);
        return true;
    }
    const uint16_t old = *r;
    if (m->byte_in_reg == 0U) {
        *r = (uint16_t)((*r & 0x00FFU) | ((unsigned)byte << 8U));
        m->byte_in_reg = 1U;
    } else {
        *r = (uint16_t)((*r & 0xFF00U) | (unsigned)byte);
        m->byte_in_reg = 0U;
        m->writes++;
    }
    if (m->pointer == TEMP_REG_CONFIG) {
        settle_config(m, old);
    }
    return true;
}

static uint8_t on_read(void *ctx) {
    temp_model_t *m = (temp_model_t *)ctx;
    uint16_t v;
    if (m->pointer == TEMP_REG_CONFIG) {
        v = m->config;
        if (m->converting) {
            if (m->conv_polls > 0U) {
                m->conv_polls--;
            }
            if (m->conv_polls == 0U) {
                m->converting = false;
                latch(m);
            }
        }
        if (!m->converting && (m->config & TEMP_CFG_SD) != 0U) {
            v = (uint16_t)(v | TEMP_CFG_OS); /* reads 1 when idle in shutdown */
        }
    } else {
        uint16_t *r = reg_ptr(m, m->pointer);
        v = (r != NULL) ? *r : 0U;
    }
    const uint8_t out = (m->byte_in_reg == 0U) ? (uint8_t)(v >> 8U) : (uint8_t)(v & 0xFFU);
    m->byte_in_reg = (uint8_t)(m->byte_in_reg ^ 1U);
    if (m->byte_in_reg == 0U) {
        m->reads++;
    }
    return out;
}

static const i2c_slave_ops_t k_ops = {on_addr, on_write, on_read, NULL};

const i2c_slave_ops_t *temp_model_ops(void) {
    return &k_ops;
}
