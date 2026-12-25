#include "canlite/can.h"

#include <string.h>

static const uint8_t k_dlc_len[16] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 12, 16, 20, 24, 32, 48, 64};

/* CRC polynomials, written without the top bit. */
#define CRC15_POLY 0x4599U
#define CRC17_POLY 0x1685BU
#define CRC21_POLY 0x102899U

/* ------------------------------------------------------------------ DLC */

uint8_t can_dlc_to_len(uint8_t dlc, bool fd) {
    uint8_t d = (dlc > 15U) ? 15U : dlc;
    if (!fd && d > 8U) {
        return 8U;
    }
    return k_dlc_len[d];
}

cl_status_t can_len_to_dlc(uint8_t len, bool fd, uint8_t *dlc) {
    if (dlc == NULL) {
        return CL_ERR_ARG;
    }
    if (!fd) {
        if (len > CAN_MAX_DATA_CLASSIC) {
            return CL_ERR_RANGE;
        }
        *dlc = len;
        return CL_OK;
    }
    for (uint8_t i = 0; i < 16U; i++) {
        if (k_dlc_len[i] == len) {
            *dlc = i;
            return CL_OK;
        }
    }
    return CL_ERR_RANGE;
}

cl_status_t can_fd_round_up(uint8_t len, uint8_t *out) {
    if (out == NULL) {
        return CL_ERR_ARG;
    }
    for (uint8_t i = 0; i < 16U; i++) {
        if (k_dlc_len[i] >= len) {
            *out = k_dlc_len[i];
            return CL_OK;
        }
    }
    return CL_ERR_RANGE;
}

/* ------------------------------------------------------------------ CRC */

/* One step of the bit-serial CRC shift register, as the CAN spec describes it. */
static uint32_t crc_step(uint32_t crc, unsigned width, uint32_t poly, uint8_t bit) {
    uint32_t top = (crc >> (width - 1U)) & 1U;
    uint32_t mask = (1U << width) - 1U;
    uint32_t next = (crc << 1U) & mask;
    if ((top ^ (uint32_t)bit) != 0U) {
        next ^= poly;
    }
    return next;
}

uint32_t can_crc_init(const uint8_t *bits, size_t n, unsigned width, uint32_t init) {
    uint32_t poly;
    switch (width) {
    case 15U:
        poly = CRC15_POLY;
        break;
    case 17U:
        poly = CRC17_POLY;
        break;
    case 21U:
        poly = CRC21_POLY;
        break;
    default:
        return 0U;
    }
    if (bits == NULL) {
        return 0U;
    }
    uint32_t crc = init & ((1U << width) - 1U);
    for (size_t i = 0; i < n; i++) {
        crc = crc_step(crc, width, poly, bits[i]);
    }
    return crc;
}

uint32_t can_crc(const uint8_t *bits, size_t n, unsigned width) {
    /* Classic CRC starts at 0. FD-style CRCs start with a 1 in the top bit. */
    const uint32_t init = (width == 15U) ? 0U : (1U << (width - 1U));
    return can_crc_init(bits, n, width, init);
}

/* ------------------------------------------------------------ validation */

cl_status_t can_frame_validate(const can_frame_t *f) {
    if (f == NULL) {
        return CL_ERR_ARG;
    }
    const bool ext = (f->flags & CAN_FLAG_EXT) != 0U;
    const bool fd = (f->flags & CAN_FLAG_FD) != 0U;
    const bool rtr = (f->flags & CAN_FLAG_RTR) != 0U;
    if ((f->flags & (uint8_t)(~(CAN_FLAG_EXT | CAN_FLAG_RTR | CAN_FLAG_FD | CAN_FLAG_BRS |
                                CAN_FLAG_ESI))) != 0U) {
        return CL_ERR_RANGE;
    }
    if (f->id > (ext ? CAN_ID_EXT_MASK : CAN_ID_STD_MASK)) {
        return CL_ERR_RANGE;
    }
    if (!fd && (f->flags & (CAN_FLAG_BRS | CAN_FLAG_ESI)) != 0U) {
        return CL_ERR_RANGE;
    }
    if (fd && rtr) {
        return CL_ERR_RANGE; /* FD has no remote frames */
    }
    uint8_t dlc;
    return can_len_to_dlc(f->len, fd, &dlc);
}

bool can_frame_equal(const can_frame_t *a, const can_frame_t *b) {
    if (a == NULL || b == NULL) {
        return false;
    }
    if (a->id != b->id || a->flags != b->flags || a->len != b->len) {
        return false;
    }
    if ((a->flags & CAN_FLAG_RTR) != 0U) {
        return true; /* a remote frame carries no data bytes */
    }
    return memcmp(a->data, b->data, a->len) == 0;
}

/* --------------------------------------------------------------- encoder */

/* Writes bits twice: once plain (needed for the CRC) and once stuffed (the wire
 * image). Stuffing: after 5 equal bits in a row, insert the opposite bit. The
 * stuff bit counts as the first bit of the next run. */
typedef struct {
    can_bits_t *out;
    uint8_t raw[CAN_BITS_MAX];
    size_t nraw;
    uint8_t last;
    uint8_t run;
    bool stuffing;
    bool overflow;
} enc_t;

static void enc_wire(enc_t *e, uint8_t b) {
    if (e->out->n >= CAN_BITS_MAX) {
        e->overflow = true;
        return;
    }
    e->out->bits[e->out->n] = b;
    e->out->n++;
}

static void enc_bit(enc_t *e, unsigned bit) {
    const uint8_t b = (uint8_t)(bit & 1U);
    if (e->nraw < CAN_BITS_MAX) {
        e->raw[e->nraw] = b;
        e->nraw++;
    } else {
        e->overflow = true;
    }
    enc_wire(e, b);
    if (!e->stuffing) {
        return;
    }
    if (b == e->last) {
        e->run++;
    } else {
        e->last = b;
        e->run = 1U;
    }
    if (e->run == 5U) {
        uint8_t s = (uint8_t)(b ^ 1U);
        enc_wire(e, s);
        e->last = s;
        e->run = 1U;
    }
}

static void enc_field(enc_t *e, uint32_t value, unsigned nbits) {
    for (unsigned i = nbits; i > 0U; i--) {
        enc_bit(e, (uint8_t)((value >> (i - 1U)) & 1U));
    }
}

cl_status_t can_encode_bits(const can_frame_t *f, bool ack, can_bits_t *out) {
    if (f == NULL || out == NULL) {
        return CL_ERR_ARG;
    }
    cl_status_t st = can_frame_validate(f);
    if (st != CL_OK) {
        return st;
    }
    const bool ext = (f->flags & CAN_FLAG_EXT) != 0U;
    const bool fd = (f->flags & CAN_FLAG_FD) != 0U;
    const bool rtr = (f->flags & CAN_FLAG_RTR) != 0U;
    uint8_t dlc = 0U;
    st = can_len_to_dlc(f->len, fd, &dlc);
    if (st != CL_OK) {
        return st;
    }

    enc_t e;
    memset(&e, 0, sizeof(e));
    e.out = out;
    e.last = 2U; /* "no bit yet" */
    e.stuffing = true;
    out->n = 0U;
    out->arb_end = 0U;

    enc_bit(&e, 0U); /* SOF */
    if (ext) {
        enc_field(&e, f->id >> 18U, 11U);     /* ID A */
        enc_bit(&e, 1U);                      /* SRR */
        enc_bit(&e, 1U);                      /* IDE */
        enc_field(&e, f->id & 0x3FFFFU, 18U); /* ID B */
        enc_bit(&e, rtr ? 1U : 0U);           /* RTR (RRS in FD) */
        out->arb_end = out->n;
    } else {
        enc_field(&e, f->id, 11U);
        enc_bit(&e, rtr ? 1U : 0U); /* RTR (RRS in FD) */
        out->arb_end = out->n;
        enc_bit(&e, 0U); /* IDE */
    }
    if (fd) {
        enc_bit(&e, 1U); /* FDF (takes the place of r0, or r1 in an extended frame) */
        enc_bit(&e, 0U); /* reserved */
        enc_bit(&e, (f->flags & CAN_FLAG_BRS) != 0U ? 1U : 0U);
        enc_bit(&e, (f->flags & CAN_FLAG_ESI) != 0U ? 1U : 0U);
    } else {
        if (ext) {
            enc_bit(&e, 0U); /* r1 */
        }
        enc_bit(&e, 0U); /* r0 */
    }
    enc_field(&e, dlc, 4U);
    if (!rtr) {
        for (uint8_t i = 0; i < f->len; i++) {
            enc_field(&e, f->data[i], 8U);
        }
    }
    const unsigned width = !fd ? 15U : ((f->len <= 16U) ? 17U : 21U);
    const uint32_t crc = can_crc(e.raw, e.nraw, width);
    enc_field(&e, crc, width);
    e.stuffing = false;         /* the tail is never stuffed */
    enc_bit(&e, 1U);            /* CRC delimiter */
    enc_bit(&e, ack ? 0U : 1U); /* ACK slot */
    enc_bit(&e, 1U);            /* ACK delimiter */
    for (unsigned i = 0; i < 7U; i++) {
        enc_bit(&e, 1U); /* end of frame */
    }
    if (e.overflow) {
        return CL_ERR_TRUNC;
    }
    return CL_OK;
}

/* --------------------------------------------------------------- decoder */

typedef struct {
    const uint8_t *bits;
    size_t n;
    size_t pos;
    uint8_t last;
    uint8_t run;
    uint8_t raw[CAN_BITS_MAX];
    size_t nraw;
} dec_t;

/* If the last 5 bits were equal, the next wire bit must be a stuff bit. Check
 * it and skip it. Done lazily, so the stuff bit after the final CRC bit is
 * handled by dec_flush(). */
static cl_status_t dec_skip_stuff(dec_t *d) {
    if (d->run < 5U) {
        return CL_OK;
    }
    if (d->pos >= d->n) {
        return CL_ERR_TRUNC;
    }
    uint8_t s = d->bits[d->pos];
    d->pos++;
    if (s > 1U) {
        return CL_ERR_ARG;
    }
    if (s == d->last) {
        return CL_ERR_STUFF; /* six equal bits in a row */
    }
    d->last = s;
    d->run = 1U;
    return CL_OK;
}

static cl_status_t dec_bit(dec_t *d, uint8_t *b) {
    cl_status_t st = dec_skip_stuff(d);
    if (st != CL_OK) {
        return st;
    }
    if (d->pos >= d->n) {
        return CL_ERR_TRUNC;
    }
    uint8_t v = d->bits[d->pos];
    d->pos++;
    if (v > 1U) {
        return CL_ERR_ARG;
    }
    if (d->nraw >= CAN_BITS_MAX) {
        return CL_ERR_TRUNC;
    }
    d->raw[d->nraw] = v;
    d->nraw++;
    if (d->run > 0U && v == d->last) {
        d->run++;
    } else {
        d->last = v;
        d->run = 1U;
    }
    *b = v;
    return CL_OK;
}

static cl_status_t dec_field(dec_t *d, unsigned nbits, uint32_t *v) {
    uint32_t acc = 0U;
    for (unsigned i = 0; i < nbits; i++) {
        uint8_t b;
        cl_status_t st = dec_bit(d, &b);
        if (st != CL_OK) {
            return st;
        }
        acc = (acc << 1U) | b;
    }
    *v = acc;
    return CL_OK;
}

/* Read one bit and demand that it has the value `want`. */
static cl_status_t dec_expect(dec_t *d, uint8_t want) {
    uint8_t b;
    cl_status_t st = dec_bit(d, &b);
    if (st != CL_OK) {
        return st;
    }
    return (b == want) ? CL_OK : CL_ERR_FORM;
}

#define TRY(call)                                                                                  \
    do {                                                                                           \
        cl_status_t try_st_ = (call);                                                              \
        if (try_st_ != CL_OK) {                                                                    \
            return try_st_;                                                                        \
        }                                                                                          \
    } while (0)

cl_status_t can_decode_bits(const uint8_t *bits, size_t nbits, can_frame_t *out, bool *acked) {
    if (bits == NULL || out == NULL) {
        return CL_ERR_ARG;
    }
    dec_t d;
    memset(&d, 0, sizeof(d));
    d.bits = bits;
    d.n = nbits;

    TRY(dec_expect(&d, 0U)); /* SOF */
    uint32_t id_a;
    TRY(dec_field(&d, 11U, &id_a));
    uint8_t b1; /* RTR for base frames, SRR for extended ones */
    uint8_t ide;
    TRY(dec_bit(&d, &b1));
    TRY(dec_bit(&d, &ide));
    uint32_t id = id_a;
    uint8_t rtr_bit = b1;
    if (ide == 1U) {
        if (b1 != 1U) {
            return CL_ERR_FORM; /* SRR must be recessive */
        }
        uint32_t id_b;
        TRY(dec_field(&d, 18U, &id_b));
        id = (id_a << 18U) | id_b;
        TRY(dec_bit(&d, &rtr_bit));
    }
    uint8_t fdf;
    TRY(dec_bit(&d, &fdf)); /* r0 (base) or r1 (extended) or FDF */
    uint8_t flags = (ide == 1U) ? CAN_FLAG_EXT : 0U;
    if (fdf == 1U) {
        if (rtr_bit != 0U) {
            return CL_ERR_FORM; /* RRS must be dominant */
        }
        uint8_t brs;
        uint8_t esi;
        TRY(dec_expect(&d, 0U)); /* reserved */
        TRY(dec_bit(&d, &brs));
        TRY(dec_bit(&d, &esi));
        flags |= CAN_FLAG_FD;
        flags |= (brs == 1U) ? CAN_FLAG_BRS : 0U;
        flags |= (esi == 1U) ? CAN_FLAG_ESI : 0U;
    } else {
        if (ide == 1U) {
            TRY(dec_expect(&d, 0U)); /* r0 */
        }
        flags |= (rtr_bit == 1U) ? CAN_FLAG_RTR : 0U;
    }
    uint32_t dlc;
    TRY(dec_field(&d, 4U, &dlc));
    const bool fd = (fdf == 1U);
    if (!fd && dlc > 8U) {
        return CL_ERR_FORM; /* real controllers accept 9..15; this decoder is strict */
    }
    can_frame_t f;
    memset(&f, 0, sizeof(f));
    f.id = id;
    f.flags = flags;
    f.len = can_dlc_to_len((uint8_t)dlc, fd);
    const bool rtr = (flags & CAN_FLAG_RTR) != 0U;
    if (!rtr) {
        for (uint8_t i = 0; i < f.len; i++) {
            uint32_t byte;
            TRY(dec_field(&d, 8U, &byte));
            f.data[i] = (uint8_t)byte;
        }
    }
    const unsigned width = !fd ? 15U : ((f.len <= 16U) ? 17U : 21U);
    const uint32_t want_crc = can_crc(d.raw, d.nraw, width);
    uint32_t got_crc;
    TRY(dec_field(&d, width, &got_crc));
    TRY(dec_skip_stuff(&d)); /* a stuff bit may follow the last CRC bit */
    if (got_crc != want_crc) {
        return CL_ERR_CRC;
    }
    /* The tail is fixed form and exactly CAN_TAIL_BITS long. */
    if (d.pos > d.n || (d.n - d.pos) < CAN_TAIL_BITS) {
        return CL_ERR_TRUNC;
    }
    if ((d.n - d.pos) != CAN_TAIL_BITS) {
        return CL_ERR_FORM;
    }
    const uint8_t *tail = &bits[d.pos];
    if (tail[1] > 1U) {
        return CL_ERR_ARG;
    }
    if (tail[0] != 1U || tail[2] != 1U) {
        return CL_ERR_FORM; /* delimiters are recessive */
    }
    for (size_t i = 3U; i < CAN_TAIL_BITS; i++) {
        if (tail[i] != 1U) {
            return CL_ERR_FORM; /* end of frame is 7 recessive bits */
        }
    }
    if (acked != NULL) {
        *acked = (tail[1] == 0U);
    }
    *out = f;
    return CL_OK;
}
