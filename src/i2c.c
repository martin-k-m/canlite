#include "canlite/i2c.h"

#include <stdio.h>
#include <string.h>

#define DEFAULT_TIMEOUT_TICKS 2000U
#define QUIET_TICKS 8U

/* ===================================================================== master */

/* Small bit helpers. The casts keep the compiler's sign-conversion check quiet. */
static bool msb_first_bit(uint8_t byte, uint8_t idx) {
    return (((unsigned)byte >> (7U - (unsigned)idx)) & 1U) != 0U;
}

static uint8_t shift_in(uint8_t value, bool bit) {
    return (uint8_t)(((unsigned)value << 1U) | (bit ? 1U : 0U));
}

void i2c_master_init(i2c_master_t *m) {
    if (m == NULL) {
        return;
    }
    memset(m, 0, sizeof(*m));
    m->state = I2C_M_IDLE;
    m->timeout_ticks = DEFAULT_TIMEOUT_TICKS;
    m->result = CL_OK;
    m->prev_sda = true;
    m->prev_scl = true;
}

bool i2c_master_busy(const i2c_master_t *m) {
    return m != NULL && m->busy;
}

cl_status_t i2c_master_result(const i2c_master_t *m) {
    return (m != NULL) ? m->result : CL_ERR_ARG;
}

cl_status_t i2c_master_submit(i2c_master_t *m, const i2c_txn_t *txn) {
    if (m == NULL || txn == NULL) {
        return CL_ERR_ARG;
    }
    if (m->busy) {
        return CL_ERR_BUSY;
    }
    if (txn->addr7 > 0x7FU) {
        return CL_ERR_RANGE;
    }
    if ((txn->wlen > 0U && txn->wbuf == NULL) || (txn->rlen > 0U && txn->rbuf == NULL)) {
        return CL_ERR_ARG;
    }
    m->txn = *txn;
    m->in_read_phase = (txn->wlen == 0U && txn->rlen > 0U);
    m->index = 0U;
    m->written = 0U;
    m->read_done = 0U;
    m->waited = 0U;
    m->pending = CL_OK;
    m->busy = true;
    m->result = CL_OK;
    m->state = I2C_M_WAIT_BUS;
    return CL_OK;
}

cl_status_t i2c_master_bus_clear(i2c_master_t *m) {
    if (m == NULL) {
        return CL_ERR_ARG;
    }
    if (m->busy) {
        return CL_ERR_BUSY;
    }
    m->busy = true;
    m->result = CL_OK;
    m->pending = CL_AGAIN; /* becomes CL_OK when SDA has been seen high */
    m->bit = 0U;           /* counts the clock pulses sent */
    m->waited = 0U;
    m->state = I2C_M_BCLR_LOW;
    return CL_OK;
}

/* Let go of both wires and report the result. */
static void master_finish(i2c_master_t *m, cl_status_t status) {
    m->pull_sda = false;
    m->pull_scl = false;
    m->state = I2C_M_IDLE;
    m->busy = false;
    m->result = status;
}

/* Begin sending the address byte of the current phase. */
static void master_begin_address(i2c_master_t *m) {
    m->cur_byte = shift_in(m->txn.addr7, m->in_read_phase);
    m->sending = true;
    m->sending_addr = true;
    m->bit = 0U;
    m->state = I2C_M_BIT_SETUP;
}

static void master_begin_write_byte(i2c_master_t *m) {
    m->cur_byte = m->txn.wbuf[m->index];
    m->sending = true;
    m->sending_addr = false;
    m->bit = 0U;
    m->state = I2C_M_BIT_SETUP;
}

static void master_begin_read_byte(i2c_master_t *m) {
    m->cur_byte = 0U;
    m->sending = false;
    m->sending_addr = false;
    m->bit = 0U;
    m->ack_to_send = (m->index + 1U < m->txn.rlen); /* NACK the last byte */
    m->state = I2C_M_BIT_SETUP;
}

/* The 9th bit of a byte is done and SCL is low again. Decide what comes next. */
static void master_byte_done(i2c_master_t *m, bool slave_acked) {
    if (m->sending_addr) {
        if (!slave_acked) {
            m->pending = CL_ERR_NACK_ADDR;
            m->state = I2C_M_STOP_SDA;
            return;
        }
        m->index = 0U;
        if (m->in_read_phase) {
            master_begin_read_byte(m);
        } else if (m->txn.wlen == 0U) {
            m->state = I2C_M_STOP_SDA; /* probe: the address was enough */
        } else {
            master_begin_write_byte(m);
        }
        return;
    }
    if (m->sending) { /* a data byte we wrote */
        if (!slave_acked) {
            m->pending = CL_ERR_NACK_DATA;
            m->state = I2C_M_STOP_SDA;
            return;
        }
        m->written++;
        m->index++;
        if (m->index < m->txn.wlen) {
            master_begin_write_byte(m);
        } else if (m->txn.rlen > 0U) {
            m->in_read_phase = true; /* repeated START, then the read phase */
            m->state = I2C_M_RSTART_SDA;
        } else {
            m->state = I2C_M_STOP_SDA;
        }
        return;
    }
    /* a data byte we read: store it */
    m->txn.rbuf[m->index] = m->cur_byte;
    m->read_done++;
    m->index++;
    if (m->index < m->txn.rlen) {
        master_begin_read_byte(m);
    } else {
        m->state = I2C_M_STOP_SDA;
    }
}

/* Count a tick spent waiting; give up after timeout_ticks. */
static bool master_wait_expired(i2c_master_t *m) {
    m->waited++;
    return m->waited > m->timeout_ticks;
}

static void master_step(i2c_master_t *m, bool sda, bool scl) {
    /* A master tells "the bus is in use" from a START it has seen, not from the
     * wire levels: both wires are high in the middle of a byte too. */
    if (m->prev_scl && scl && m->prev_sda && !sda) {
        m->bus_busy = true;
    } else if (m->prev_scl && scl && !m->prev_sda && sda) {
        m->bus_busy = false;
    }
    m->prev_sda = sda;
    m->prev_scl = scl;
    switch (m->state) {
    case I2C_M_IDLE:
        break;
    case I2C_M_WAIT_BUS:
        if (sda && scl && !m->bus_busy) {
            m->pull_sda = true; /* START: SDA falls while SCL is high */
            m->state = I2C_M_START_SCL;
            m->waited = 0U;
        } else if (master_wait_expired(m)) {
            master_finish(m, CL_ERR_BUSY);
        }
        break;
    case I2C_M_START_SDA:
        if (sda && scl) {
            m->pull_sda = true;
            m->state = I2C_M_START_SCL;
            m->waited = 0U;
        } else if (master_wait_expired(m)) {
            master_finish(m, CL_ERR_TIMEOUT);
        }
        break;
    case I2C_M_START_SCL:
        m->pull_scl = true;
        master_begin_address(m);
        break;
    case I2C_M_RSTART_SDA:
        m->pull_sda = false; /* SCL is low, so letting SDA go high is safe */
        m->state = I2C_M_RSTART_SCL;
        break;
    case I2C_M_RSTART_SCL:
        m->pull_scl = false;
        m->waited = 0U;
        m->state = I2C_M_START_SDA;
        break;
    case I2C_M_BIT_SETUP: {
        bool level;
        if (m->sending) {
            level = (m->bit < 8U) ? msb_first_bit(m->cur_byte, m->bit) : true;
        } else {
            level = (m->bit < 8U) ? true : !m->ack_to_send; /* ACK = pull low */
        }
        m->pull_sda = !level;
        m->state = I2C_M_BIT_RISE;
        break;
    }
    case I2C_M_BIT_RISE:
        m->pull_scl = false;
        m->waited = 0U;
        m->state = I2C_M_BIT_HIGH;
        break;
    case I2C_M_BIT_HIGH:
        if (!scl) {
            /* Someone holds the clock low: clock stretching. Wait. */
            if (master_wait_expired(m)) {
                master_finish(m, CL_ERR_TIMEOUT);
            }
            break;
        }
        if (m->sending && m->bit < 8U) {
            const bool sent = msb_first_bit(m->cur_byte, m->bit);
            if (sent && !sda) {
                master_finish(m, CL_ERR_ARB_LOST); /* I sent 1, the wire says 0 */
                break;
            }
        }
        if (m->sending && m->bit == 8U) {
            m->slave_acked = !sda;
        } else if (!m->sending && m->bit < 8U) {
            m->cur_byte = shift_in(m->cur_byte, sda);
        }
        m->state = I2C_M_BIT_FALL;
        break;
    case I2C_M_BIT_FALL:
        m->pull_scl = true;
        if (m->bit < 8U) {
            m->bit++;
            m->state = I2C_M_BIT_SETUP;
        } else {
            m->pull_sda = false;
            master_byte_done(m, m->sending ? m->slave_acked : true);
        }
        break;
    case I2C_M_BCLR_LOW:
        m->pull_sda = false;
        m->pull_scl = true;
        m->state = I2C_M_BCLR_RISE;
        break;
    case I2C_M_BCLR_RISE:
        m->pull_scl = false;
        m->waited = 0U;
        m->state = I2C_M_BCLR_HIGH;
        break;
    case I2C_M_BCLR_HIGH:
        if (!scl) {
            if (master_wait_expired(m)) {
                master_finish(m, CL_ERR_TIMEOUT); /* somebody holds the clock low */
            }
            break;
        }
        m->bit++;
        if (sda) {
            m->pending = CL_OK;
        }
        m->state = I2C_M_BCLR_FALL;
        break;
    case I2C_M_BCLR_FALL:
        m->pull_scl = true;
        if (m->pending == CL_OK) {
            m->state = I2C_M_STOP_SDA; /* SDA is free: finish with a STOP */
        } else if (m->bit >= 9U) {
            master_finish(m, CL_ERR_BUSY); /* 9 pulses and SDA is still low */
        } else {
            m->state = I2C_M_BCLR_RISE;
        }
        break;
    case I2C_M_STOP_SDA:
        m->pull_sda = true; /* SCL is low: SDA low is safe */
        m->state = I2C_M_STOP_SCL;
        break;
    case I2C_M_STOP_SCL:
        m->pull_scl = false;
        m->waited = 0U;
        m->state = I2C_M_STOP_DONE;
        break;
    case I2C_M_STOP_DONE:
        if (!scl) {
            if (master_wait_expired(m)) {
                master_finish(m, CL_ERR_TIMEOUT);
            }
            break;
        }
        m->pull_sda = false; /* STOP: SDA rises while SCL is high */
        m->pull_scl = false;
        m->state = I2C_M_IDLE;
        m->busy = false;
        m->result = m->pending;
        break;
    }
}

/* ====================================================================== slave */

void i2c_slave_init(i2c_slave_t *s, uint8_t addr7, const i2c_slave_ops_t *ops, void *ctx) {
    if (s == NULL) {
        return;
    }
    memset(s, 0, sizeof(*s));
    s->addr7 = addr7;
    s->ops = ops;
    s->ctx = ctx;
    s->state = I2C_S_IDLE;
    s->prev_sda = true;
    s->prev_scl = true;
}

static void slave_stretch(i2c_slave_t *s) {
    if (s->stretch_ticks > 0U) {
        s->pull_scl = true;
        s->stretch_left = s->stretch_ticks;
    }
}

static void slave_end_transfer(i2c_slave_t *s) {
    if (s->addressed && s->ops != NULL && s->ops->on_end != NULL) {
        s->ops->on_end(s->ctx);
    }
    s->addressed = false;
}

/* Load the next byte to send and put its top bit on SDA. */
static void slave_begin_tx(i2c_slave_t *s) {
    s->tx_byte = (s->ops != NULL && s->ops->on_read != NULL) ? s->ops->on_read(s->ctx) : 0xFFU;
    s->bits = 0U;
    s->pull_sda = ((s->tx_byte & 0x80U) == 0U);
    s->state = I2C_S_TX;
}

static void slave_on_rising(i2c_slave_t *s, bool sda) {
    switch (s->state) {
    case I2C_S_ADDR:
    case I2C_S_RX:
        if (s->bits < 8U) {
            s->shift = shift_in(s->shift, sda);
            s->bits++;
        }
        break;
    case I2C_S_TX_ACK:
        s->master_ack = !sda;
        break;
    case I2C_S_IDLE:
    case I2C_S_ADDR_ACK:
    case I2C_S_RX_ACK:
    case I2C_S_TX:
    case I2C_S_IGNORE:
        break;
    }
}

static void slave_on_falling(i2c_slave_t *s) {
    switch (s->state) {
    case I2C_S_ADDR:
        if (s->bits == 8U) {
            const uint8_t addr = (uint8_t)(s->shift >> 1U);
            s->is_read = ((s->shift & 1U) != 0U);
            bool ack = (addr == s->addr7);
            if (ack && s->ops != NULL && s->ops->on_addr != NULL) {
                ack = s->ops->on_addr(s->ctx, s->is_read);
            }
            if (ack) {
                s->pull_sda = true; /* ACK */
                s->addressed = true;
                s->state = I2C_S_ADDR_ACK;
                slave_stretch(s);
            } else {
                s->state = I2C_S_IGNORE;
            }
        }
        break;
    case I2C_S_ADDR_ACK:
        s->pull_sda = false;
        if (s->is_read) {
            slave_begin_tx(s);
        } else {
            s->state = I2C_S_RX;
            s->bits = 0U;
            s->shift = 0U;
        }
        break;
    case I2C_S_RX:
        if (s->bits == 8U) {
            bool ack = true;
            if (s->ops != NULL && s->ops->on_write != NULL) {
                ack = s->ops->on_write(s->ctx, s->shift);
            }
            if (ack) {
                s->pull_sda = true;
                s->state = I2C_S_RX_ACK;
            } else {
                s->state = I2C_S_IGNORE;
            }
            slave_stretch(s);
        }
        break;
    case I2C_S_RX_ACK:
        s->pull_sda = false;
        s->state = I2C_S_RX;
        s->bits = 0U;
        s->shift = 0U;
        break;
    case I2C_S_TX:
        s->bits++;
        if (s->bits < 8U) {
            s->pull_sda = !msb_first_bit(s->tx_byte, s->bits);
        } else {
            s->pull_sda = false; /* let go: the master answers with ACK or NACK */
            s->state = I2C_S_TX_ACK;
        }
        break;
    case I2C_S_TX_ACK:
        if (s->master_ack) {
            slave_begin_tx(s);
            slave_stretch(s);
        } else {
            s->state = I2C_S_IGNORE;
        }
        break;
    case I2C_S_IDLE:
    case I2C_S_IGNORE:
        break;
    }
}

static void slave_step(i2c_slave_t *s, bool sda, bool scl) {
    const bool prev_sda = s->prev_sda;
    const bool prev_scl = s->prev_scl;
    s->prev_sda = sda;
    s->prev_scl = scl;

    if (s->stretch_left > 0U) {
        s->stretch_left--;
        if (s->stretch_left == 0U) {
            s->pull_scl = false;
        }
    }
    if (prev_scl && scl && prev_sda && !sda) { /* START or repeated START */
        slave_end_transfer(s);
        s->state = I2C_S_ADDR;
        s->bits = 0U;
        s->shift = 0U;
        s->pull_sda = false;
        return;
    }
    if (prev_scl && scl && !prev_sda && sda) { /* STOP */
        slave_end_transfer(s);
        s->state = I2C_S_IDLE;
        s->pull_sda = false;
        return;
    }
    if (!prev_scl && scl) {
        slave_on_rising(s, sda);
    } else if (prev_scl && !scl) {
        slave_on_falling(s);
    }
}

/* ================================================================== the bus */

cl_status_t i2c_bus_init(i2c_bus_t *bus, uint32_t scl_hz) {
    if (bus == NULL) {
        return CL_ERR_ARG;
    }
    if (scl_hz < 1000U || scl_hz > 1000000U) {
        return CL_ERR_RANGE;
    }
    memset(bus, 0, sizeof(*bus));
    bus->tick_ns = 250000000U / scl_hz; /* an SCL period is 4 ticks */
    bus->sda = true;
    bus->scl = true;
    bus->mon_prev_sda = true;
    bus->mon_prev_scl = true;
    return CL_OK;
}

void i2c_bus_set_event_sink(i2c_bus_t *bus, i2c_event_fn fn, void *ctx) {
    if (bus != NULL) {
        bus->on_event = fn;
        bus->event_ctx = ctx;
    }
}

cl_status_t i2c_bus_add_master(i2c_bus_t *bus, i2c_master_t *m) {
    if (bus == NULL || m == NULL) {
        return CL_ERR_ARG;
    }
    if (bus->nmasters >= I2C_MAX_MASTERS) {
        return CL_ERR_RANGE;
    }
    bus->masters[bus->nmasters] = m;
    bus->nmasters++;
    return CL_OK;
}

cl_status_t i2c_bus_add_slave(i2c_bus_t *bus, i2c_slave_t *s) {
    if (bus == NULL || s == NULL) {
        return CL_ERR_ARG;
    }
    if (bus->nslaves >= I2C_MAX_SLAVES) {
        return CL_ERR_RANGE;
    }
    bus->slaves[bus->nslaves] = s;
    bus->nslaves++;
    return CL_OK;
}

static void monitor_emit(i2c_bus_t *bus, i2c_event_kind_t kind, uint8_t value, bool read,
                         bool ack) {
    if (bus->on_event == NULL) {
        return;
    }
    i2c_event_t ev;
    ev.kind = kind;
    ev.t_ns = bus->tick * bus->tick_ns;
    ev.value = value;
    ev.read = read;
    ev.ack = ack;
    bus->on_event(bus->event_ctx, &ev);
}

/* The decoder: it only watches the two wires. */
static void monitor_step(i2c_bus_t *bus, bool sda, bool scl) {
    const bool prev_sda = bus->mon_prev_sda;
    const bool prev_scl = bus->mon_prev_scl;
    bus->mon_prev_sda = sda;
    bus->mon_prev_scl = scl;
    if (prev_scl && scl && prev_sda && !sda) {
        monitor_emit(bus, bus->mon_active ? I2C_EV_REPEATED_START : I2C_EV_START, 0U, false, false);
        bus->mon_active = true;
        bus->mon_bits = 0U;
        bus->mon_shift = 0U;
        bus->mon_first = true;
    } else if (prev_scl && scl && !prev_sda && sda) {
        if (bus->mon_active) {
            monitor_emit(bus, I2C_EV_STOP, 0U, false, false);
        }
        bus->mon_active = false;
    } else if (!prev_scl && scl && bus->mon_active) {
        if (bus->mon_bits < 8U) {
            bus->mon_shift = shift_in(bus->mon_shift, sda);
            bus->mon_bits++;
        } else {
            const bool ack = !sda;
            if (bus->mon_first) {
                bus->mon_read = ((bus->mon_shift & 1U) != 0U);
                monitor_emit(bus, I2C_EV_ADDRESS, (uint8_t)(bus->mon_shift >> 1U), bus->mon_read,
                             ack);
                bus->mon_first = false;
            } else {
                monitor_emit(bus, I2C_EV_DATA, bus->mon_shift, bus->mon_read, ack);
            }
            bus->mon_bits = 0U;
            bus->mon_shift = 0U;
        }
    }
}

void i2c_bus_tick(i2c_bus_t *bus) {
    if (bus == NULL) {
        return;
    }
    /* 1. the wires: high unless somebody pulls them low */
    bool sda = true;
    bool scl = true;
    for (unsigned i = 0; i < bus->nmasters; i++) {
        sda = sda && !bus->masters[i]->pull_sda;
        scl = scl && !bus->masters[i]->pull_scl;
    }
    for (unsigned i = 0; i < bus->nslaves; i++) {
        sda = sda && !bus->slaves[i]->pull_sda;
        scl = scl && !bus->slaves[i]->pull_scl;
    }
    bus->sda = sda;
    bus->scl = scl;
    /* 2. everybody looks at the wires and decides what to pull next */
    monitor_step(bus, sda, scl);
    for (unsigned i = 0; i < bus->nmasters; i++) {
        master_step(bus->masters[i], sda, scl);
    }
    for (unsigned i = 0; i < bus->nslaves; i++) {
        slave_step(bus->slaves[i], sda, scl);
    }
    bus->tick++;
}

bool i2c_bus_run_until_idle(i2c_bus_t *bus, uint32_t max_ticks) {
    if (bus == NULL) {
        return false;
    }
    uint32_t quiet = 0U;
    for (uint32_t t = 0; t < max_ticks; t++) {
        i2c_bus_tick(bus);
        bool idle = bus->sda && bus->scl;
        for (unsigned i = 0; i < bus->nmasters; i++) {
            idle = idle && !bus->masters[i]->busy;
        }
        for (unsigned i = 0; i < bus->nslaves; i++) {
            idle = idle && bus->slaves[i]->stretch_left == 0U;
        }
        quiet = idle ? quiet + 1U : 0U;
        if (quiet >= QUIET_TICKS) {
            return true;
        }
    }
    return false;
}

/* =============================================================== formatting */

size_t i2c_event_format(const i2c_event_t *ev, const char *busname, char *buf, size_t cap) {
    if (ev == NULL || busname == NULL || buf == NULL || cap == 0U) {
        return 0U;
    }
    const unsigned long long us = ev->t_ns / 1000ULL;
    const unsigned long long sec = us / 1000000ULL;
    const unsigned long long frac = us % 1000000ULL;
    int w;
    switch (ev->kind) {
    case I2C_EV_START:
        w = snprintf(buf, cap, "%llu.%06llu %s START", sec, frac, busname);
        break;
    case I2C_EV_REPEATED_START:
        w = snprintf(buf, cap, "%llu.%06llu %s RSTART", sec, frac, busname);
        break;
    case I2C_EV_ADDRESS:
        w = snprintf(buf, cap, "%llu.%06llu %s ADDR %02X %c %s", sec, frac, busname,
                     (unsigned)ev->value, ev->read ? 'R' : 'W', ev->ack ? "ACK" : "NACK");
        break;
    case I2C_EV_DATA:
        w = snprintf(buf, cap, "%llu.%06llu %s DATA %02X %s", sec, frac, busname,
                     (unsigned)ev->value, ev->ack ? "ACK" : "NACK");
        break;
    case I2C_EV_STOP:
        w = snprintf(buf, cap, "%llu.%06llu %s STOP", sec, frac, busname);
        break;
    default:
        return 0U;
    }
    return (w > 0 && (size_t)w < cap) ? (size_t)w : 0U;
}
