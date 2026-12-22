#include "temp_model.h"

/* Round to the nearest 0.0625 C step, saturate to the 12-bit range, and left-align. */
static uint16_t encode_temp(int32_t milli_c) {
    int32_t steps = (milli_c >= 0) ? (milli_c * 2 + 62) / 125 : -((-milli_c * 2 + 62) / 125);
    if (steps > 2047) {
        steps = 2047;
    }
    if (steps < -2048) {
        steps = -2048;
    }
    return (uint16_t)(((uint32_t)steps & 0x0FFFU) << 4U);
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
    m->temp_reg = encode_temp(milli_c);
}

void temp_model_set_milli_c(temp_model_t *m, int32_t milli_c) {
    m->true_milli_c = milli_c;
    if ((m->config & TEMP_CFG_SD) == 0U) {
        m->temp_reg = encode_temp(milli_c);
    }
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
    return true;
}

static bool on_write(void *ctx, uint8_t byte) {
    temp_model_t *m = (temp_model_t *)ctx;
    if (m->pointer_next) {
        if (byte > TEMP_REG_THIGH) {
            return false; /* no such register */
        }
        m->pointer = byte;
        m->pointer_next = false;
        m->byte_in_reg = 0U;
        return true;
    }
    if (m->pointer == TEMP_REG_TEMP) {
        return false; /* read only */
    }
    uint16_t *r = reg_ptr(m, m->pointer);
    if (m->pointer == TEMP_REG_CONFIG && m->lock_config) {
        m->byte_in_reg = (uint8_t)(m->byte_in_reg ^ 1U);
        return true;
    }
    if (m->byte_in_reg == 0U) {
        *r = (uint16_t)((*r & 0x00FFU) | ((unsigned)byte << 8U));
        m->byte_in_reg = 1U;
    } else {
        *r = (uint16_t)((*r & 0xFF00U) | (unsigned)byte);
        m->byte_in_reg = 0U;
        m->writes++;
        if (m->pointer == TEMP_REG_CONFIG) {
            const bool shutdown = (m->config & TEMP_CFG_SD) != 0U;
            if (shutdown && (m->config & TEMP_CFG_OS) != 0U) {
                m->converting = true; /* one-shot started */
                m->conv_polls = m->conv_polls_set;
            }
            m->config = (uint16_t)(m->config & (uint16_t)~TEMP_CFG_OS);
            if (!shutdown) {
                m->temp_reg = encode_temp(m->true_milli_c);
            }
        }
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
                m->temp_reg = encode_temp(m->true_milli_c);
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
