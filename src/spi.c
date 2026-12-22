#include "canlite/spi.h"

#include <string.h>

static bool cpol_of(spi_mode_t m) {
    return ((unsigned)m >> 1U) != 0U;
}

static bool cpha_of(spi_mode_t m) {
    return ((unsigned)m & 1U) != 0U;
}

static bool msb_first_bit(uint8_t byte, uint8_t idx) {
    return (((unsigned)byte >> (7U - (unsigned)idx)) & 1U) != 0U;
}

cl_status_t spi_bus_init(spi_bus_t *bus, uint32_t clock_hz, spi_mode_t master_mode) {
    if (bus == NULL) {
        return CL_ERR_ARG;
    }
    if (clock_hz < 1000U || clock_hz > 50000000U || (unsigned)master_mode > 3U) {
        return CL_ERR_RANGE;
    }
    memset(bus, 0, sizeof(*bus));
    bus->master_mode = master_mode;
    bus->half_period_ns = 500000000U / clock_hz;
    bus->sck = cpol_of(master_mode);
    bus->mosi = true;
    bus->mosi_prev = true;
    bus->miso = true;
    for (unsigned i = 0; i < SPI_MAX_SLAVES; i++) {
        bus->cs_n[i] = true;
    }
    return CL_OK;
}

void spi_bus_set_wave_sink(spi_bus_t *bus, spi_wave_fn fn, void *ctx) {
    if (bus != NULL) {
        bus->on_wave = fn;
        bus->wave_ctx = ctx;
    }
}

void spi_slave_init(spi_slave_t *s, spi_mode_t mode, const spi_slave_ops_t *ops, void *ctx) {
    if (s == NULL) {
        return;
    }
    memset(s, 0, sizeof(*s));
    s->mode = mode;
    s->ops = ops;
    s->ctx = ctx;
    s->miso = true;
    s->sck_prev = cpol_of(mode);
}

int spi_bus_add_slave(spi_bus_t *bus, spi_slave_t *s) {
    if (bus == NULL || s == NULL) {
        return CL_ERR_ARG; /* enum constants are ints in C */
    }
    if (bus->nslaves >= SPI_MAX_SLAVES) {
        return CL_ERR_RANGE;
    }
    bus->slave[bus->nslaves] = s;
    bus->nslaves++;
    return (int)(bus->nslaves - 1U);
}

/* ------------------------------------------------------------------- slave */

/* The slave looks at the wires and reacts to edges. */
static void slave_update(spi_slave_t *s, bool sck, bool mosi, bool cs_n) {
    if (!cs_n && !s->selected) {
        s->selected = true;
        s->out_byte = (s->ops != NULL && s->ops->select != NULL) ? s->ops->select(s->ctx) : 0xFFU;
        s->in_bits = 0U;
        s->in_shift = 0U;
        s->sck_prev = sck;
        if (cpha_of(s->mode)) {
            s->out_idx = 0U; /* first bit appears on the first leading edge */
            s->miso = true;
        } else {
            s->miso = msb_first_bit(s->out_byte, 0U); /* first bit is out before any clock */
            s->out_idx = 1U;
        }
        return;
    }
    if (cs_n && s->selected) {
        s->selected = false;
        s->miso = true;
        if (s->ops != NULL && s->ops->deselect != NULL) {
            s->ops->deselect(s->ctx);
        }
        s->sck_prev = sck;
        return;
    }
    if (!s->selected || sck == s->sck_prev) {
        s->sck_prev = sck;
        return;
    }
    s->sck_prev = sck;
    const bool leading = (sck != cpol_of(s->mode));
    const bool sample_edge = cpha_of(s->mode) ? !leading : leading;
    if (sample_edge) {
        s->in_shift = (uint8_t)(((unsigned)s->in_shift << 1U) | (mosi ? 1U : 0U));
        s->in_bits++;
        if (s->in_bits == 8U) {
            s->out_byte = (s->ops != NULL && s->ops->transfer != NULL)
                              ? s->ops->transfer(s->ctx, s->in_shift)
                              : 0xFFU;
            s->in_bits = 0U;
            s->out_idx = 0U;
        }
    } else if (s->out_idx < 8U) {
        s->miso = msb_first_bit(s->out_byte, s->out_idx);
        s->out_idx++;
    }
}

/* ----------------------------------------------------------------- master */

/* Put the wire levels out, let every slave react, then work out what MISO is.
 * A slave that samples at this edge sees MOSI as it was before the edge. */
static void propagate(spi_bus_t *bus) {
    bool miso = true;
    for (unsigned i = 0; i < bus->nslaves; i++) {
        slave_update(bus->slave[i], bus->sck, bus->mosi_prev, bus->cs_n[i]);
        if (bus->slave[i]->selected) {
            miso = bus->slave[i]->miso;
        }
    }
    bus->miso = miso;
    bus->mosi_prev = bus->mosi;
    if (bus->on_wave != NULL) {
        bool cs_any = true;
        for (unsigned i = 0; i < bus->nslaves; i++) {
            cs_any = cs_any && bus->cs_n[i];
        }
        bus->on_wave(bus->wave_ctx, bus->now_ns, bus->sck, bus->mosi, bus->miso, cs_any);
    }
}

static void wait_half_period(spi_bus_t *bus) {
    bus->now_ns += bus->half_period_ns;
}

cl_status_t spi_bus_transfer(spi_bus_t *bus, int cs, const uint8_t *tx, uint8_t *rx, size_t len) {
    if (bus == NULL || cs < 0 || (unsigned)cs >= bus->nslaves) {
        return CL_ERR_ARG;
    }
    if (len == 0U) {
        return CL_ERR_RANGE;
    }
    const bool cpol = cpol_of(bus->master_mode);
    const bool cpha = cpha_of(bus->master_mode);
    bus->sck = cpol;
    bus->cs_n[cs] = false;
    wait_half_period(bus);
    propagate(bus); /* CS falls: the slave wakes up */
    for (size_t i = 0; i < len; i++) {
        const uint8_t out = (tx != NULL) ? tx[i] : 0xFFU;
        uint8_t in = 0U;
        for (uint8_t bit = 0; bit < 8U; bit++) {
            const bool mosi_bit = msb_first_bit(out, bit);
            bool sampled;
            if (!cpha) {
                bus->mosi = mosi_bit; /* data first, then the leading edge samples it */
                propagate(bus);
                wait_half_period(bus);
                sampled = bus->miso; /* the level before the edge */
                bus->sck = !cpol;
                propagate(bus);
                wait_half_period(bus);
                bus->sck = cpol;
                propagate(bus);
            } else {
                wait_half_period(bus);
                bus->sck = !cpol; /* leading edge: data changes */
                bus->mosi = mosi_bit;
                propagate(bus);
                wait_half_period(bus);
                sampled = bus->miso; /* trailing edge: sample the level before the edge */
                bus->sck = cpol;
                propagate(bus);
            }
            in = (uint8_t)(((unsigned)in << 1U) | (sampled ? 1U : 0U));
        }
        if (rx != NULL) {
            rx[i] = in;
        }
    }
    wait_half_period(bus);
    bus->cs_n[cs] = true;
    bus->mosi = true;
    propagate(bus); /* CS rises */
    wait_half_period(bus);
    return CL_OK;
}
