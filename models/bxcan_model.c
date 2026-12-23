#include "bxcan_model.h"

#include <string.h>

#include "bxcan_port.h"

#define MAX_MODELS 4U
#define IDX(field) (offsetof(bxcan_regs_t, field) / 4U)
#define TME_ALL (BXCAN_TSR_TME(0U) | BXCAN_TSR_TME(1U) | BXCAN_TSR_TME(2U))
#define RFR_W1C (BXCAN_RFR_FULL | BXCAN_RFR_FOVR)

static bxcan_model_t *all[MAX_MODELS];
static unsigned nall;
static void (*access_hook)(void *ctx, bool irq_ok);
static void *access_ctx;
static uint32_t irq_off;

void bxcan_model_reset_all(void) {
    nall = 0;
    access_hook = NULL;
    access_ctx = NULL;
    irq_off = 0;
}

void bxcan_model_set_hook(void (*hook)(void *ctx, bool irq_ok), void *ctx) {
    access_hook = hook;
    access_ctx = ctx;
}

void bxcan_model_init(bxcan_model_t *m) {
    memset(m, 0, sizeof(*m));
    /* Reset values as printed in the manual. */
    m->reg[IDX(MCR)] = BXCAN_MCR_DBF | BXCAN_MCR_SLEEP;
    m->reg[IDX(MSR)] = 0xC00U | BXCAN_MSR_SLAK;
    m->reg[IDX(TSR)] = TME_ALL;
    m->reg[IDX(BTR)] = 0x01230000U;
    m->reg[IDX(FMR)] = 0x2A1C0E01U;
    m->mode_delay = 3;
    m->release_delay = 1;
    if (nall < MAX_MODELS) {
        all[nall++] = m;
    }
}

static void violation(bxcan_model_t *m) {
    m->violations++;
}

/* Find the controller that owns an address, and the register number in it. */
static bxcan_model_t *owner(const volatile uint32_t *reg, size_t *idx) {
    const uintptr_t a = (uintptr_t)reg;
    for (unsigned i = 0; i < nall; i++) {
        const uintptr_t base = (uintptr_t)&all[i]->window;
        if (a >= base && a < base + sizeof(bxcan_regs_t)) {
            *idx = (size_t)(a - base) / 4U;
            return all[i];
        }
    }
    return NULL;
}

static void after_access(void) {
    if (access_hook != NULL) {
        access_hook(access_ctx, irq_off == 0U);
    }
}

uint32_t bxcan_irq_save(void) {
    const uint32_t old = irq_off;
    irq_off = 1;
    return old;
}

void bxcan_irq_restore(uint32_t primask) {
    irq_off = primask;
    after_access(); /* an interrupt that waited comes right now */
}

/* ------------------------------------------------------------ mailboxes */

static uint32_t box_key(const bxcan_model_t *m, int box) {
    const uint32_t tir = m->reg[IDX(TX) + (size_t)box * 4U];
    const uint32_t rtr = (tir >> 1U) & 1U;
    if ((tir & BXCAN_IR_IDE) == 0U) {
        return (tir & 0xFFE00000U) | (rtr << 20U);
    }
    return (tir & 0xFFE00000U) | (3U << 19U) | (((tir >> 3U) & 0x3FFFFU) << 1U) | rtr;
}

int bxcan_model_next_box(const bxcan_model_t *m) {
    int best = -1;
    for (int b = 0; b < 3; b++) {
        /* A strict comparison: with equal identifiers the lower mailbox number goes first. */
        if (m->box[b] != BXM_EMPTY && (best < 0 || box_key(m, b) < box_key(m, best))) {
            best = b;
        }
    }
    return best;
}

static void box_done(bxcan_model_t *m, unsigned b, bool txok) {
    m->box[b] = BXM_EMPTY;
    m->abort_asked[b] = false;
    uint32_t *tsr = &m->reg[IDX(TSR)];
    *tsr &= ~(BXCAN_TSR_ABRQ(b) | BXCAN_TSR_TXOK(b));
    *tsr |= BXCAN_TSR_RQCP(b) | BXCAN_TSR_TME(b) | (txok ? BXCAN_TSR_TXOK(b) : 0U);
    m->reg[IDX(TX) + (size_t)b * 4U] &= ~BXCAN_IR_TXRQ;
}

int bxcan_model_tx_start(bxcan_model_t *m) {
    const int b = bxcan_model_next_box(m);
    if (b >= 0) {
        m->box[b] = BXM_ON_WIRE;
    }
    return b;
}

void bxcan_model_tx_end(bxcan_model_t *m, int box, bool ok) {
    const unsigned b = (unsigned)box;
    if (ok) {
        box_done(m, b, true);
    } else if (m->abort_asked[b]) {
        box_done(m, b, false);
    } else {
        m->box[b] = BXM_PENDING; /* the hardware tries again by itself */
        m->reg[IDX(TSR)] |= BXCAN_TSR_TERR(b);
    }
}

void bxcan_model_box_frame(const bxcan_model_t *m, int box, can_frame_t *f) {
    const uint32_t *r = &m->reg[IDX(TX) + (size_t)box * 4U];
    memset(f, 0, sizeof(*f));
    f->flags = (uint8_t)((((r[0] & BXCAN_IR_IDE) != 0U) ? CAN_FLAG_EXT : 0U) |
                         (((r[0] & BXCAN_IR_RTR) != 0U) ? CAN_FLAG_RTR : 0U));
    f->id = ((r[0] & BXCAN_IR_IDE) != 0U) ? (r[0] >> 3U) : (r[0] >> 21U);
    f->len = (uint8_t)(r[1] & 0xFU);
    for (unsigned i = 0; i < 8U && i < f->len; i++) {
        f->data[i] = (uint8_t)(r[2U + i / 4U] >> (8U * (i % 4U)));
    }
}

static void write_tsr(bxcan_model_t *m, uint32_t v) {
    for (unsigned b = 0; b < 3U; b++) {
        if ((v & BXCAN_TSR_RQCP(b)) != 0U) {
            m->reg[IDX(TSR)] &= ~(0xFU << (8U * b));
        }
        if ((v & BXCAN_TSR_ABRQ(b)) != 0U) {
            if (m->box[b] == BXM_PENDING) {
                box_done(m, b, false);
            } else if (m->box[b] == BXM_ON_WIRE) {
                m->abort_asked[b] = true;
                m->reg[IDX(TSR)] |= BXCAN_TSR_ABRQ(b);
            }
        }
    }
}

static void write_tx_box(bxcan_model_t *m, size_t idx, uint32_t v) {
    const unsigned b = (unsigned)((idx - IDX(TX)) / 4U);
    if (m->box[b] != BXM_EMPTY) {
        violation(m); /* write protected while the hardware owns it */
        return;
    }
    m->reg[idx] = v;
    if ((idx - IDX(TX)) % 4U == 0U && (v & BXCAN_IR_TXRQ) != 0U) {
        m->box[b] = BXM_PENDING;
        m->reg[IDX(TSR)] &= ~(BXCAN_TSR_TME(b) | (0xFU << (8U * b)));
    }
}

/* -------------------------------------------------------- receive FIFO 0 */

static bool filters_accept(const bxcan_model_t *m, uint32_t rir) {
    if ((m->reg[IDX(FMR)] & BXCAN_FMR_FINIT) != 0U) {
        return false;
    }
    for (unsigned bank = 0; bank < 14U; bank++) {
        const uint32_t bit = 1U << bank;
        if ((m->reg[IDX(FA1R)] & bit) == 0U || (m->reg[IDX(FS1R)] & bit) == 0U ||
            (m->reg[IDX(FFA1R)] & bit) != 0U) {
            continue;
        }
        const uint32_t a = m->reg[IDX(BANK) + (size_t)bank * 2U];
        const uint32_t b = m->reg[IDX(BANK) + (size_t)bank * 2U + 1U];
        const bool list = (m->reg[IDX(FM1R)] & bit) != 0U;
        if (list ? (rir == a || rir == b) : ((rir & b) == (a & b))) {
            return true;
        }
    }
    return false;
}

bool bxcan_model_on_bus(const bxcan_model_t *m) {
    return !m->dead && (m->reg[IDX(MSR)] & (BXCAN_MSR_INAK | BXCAN_MSR_SLAK)) == 0U &&
           (m->reg[IDX(ESR)] & BXCAN_ESR_BOFF) == 0U;
}

bool bxcan_model_rx(bxcan_model_t *m, const can_frame_t *f) {
    bxm_msg_t x = {0};
    const uint32_t rtr = ((f->flags & CAN_FLAG_RTR) != 0U) ? BXCAN_IR_RTR : 0U;
    x.rir = ((f->flags & CAN_FLAG_EXT) != 0U) ? ((f->id << 3U) | BXCAN_IR_IDE | rtr)
                                              : ((f->id << 21U) | rtr);
    x.rdtr = f->len;
    for (unsigned i = 0; i < 4U; i++) {
        x.lo |= (uint32_t)f->data[i] << (8U * i);
        x.hi |= (uint32_t)f->data[4U + i] << (8U * i);
    }
    if (!bxcan_model_on_bus(m) || !filters_accept(m, x.rir)) {
        return false;
    }
    uint32_t *rfr = &m->reg[IDX(RF0R)];
    if (m->fifo_n == 3U) {
        *rfr |= BXCAN_RFR_FOVR;
        if ((m->reg[IDX(MCR)] & BXCAN_MCR_RFLM) == 0U) {
            m->fifo[2] = x; /* overwrites the last one stored */
        }
        return true;
    }
    m->fifo[m->fifo_n++] = x;
    if (m->fifo_n == 3U) {
        *rfr |= BXCAN_RFR_FULL;
    }
    return true;
}

static void fifo_release(bxcan_model_t *m) {
    if (m->fifo_n > 0U) {
        m->fifo[0] = m->fifo[1];
        m->fifo[1] = m->fifo[2];
        m->fifo_n--;
    }
    m->reg[IDX(RF0R)] &= ~BXCAN_RFR_RFOM;
}

/* ---------------------------------------------------------------- errors */

void bxcan_model_set_counters(bxcan_model_t *m, unsigned tec, unsigned rec) {
    m->tec = tec;
    m->rec = rec;
    uint32_t *esr = &m->reg[IDX(ESR)];
    const uint32_t before = *esr;
    uint32_t now = before & (BXCAN_ESR_LEC_MASK << BXCAN_ESR_LEC_POS);
    now |= ((tec & 0xFFU) << BXCAN_ESR_TEC_POS) | ((rec & 0xFFU) << BXCAN_ESR_REC_POS);
    now |= (tec >= 96U || rec >= 96U) ? BXCAN_ESR_EWGF : 0U;
    now |= (tec > 127U || rec > 127U) ? BXCAN_ESR_EPVF : 0U;
    if (tec > 255U) {
        now |= BXCAN_ESR_BOFF;
        m->recovery_armed = false;
        m->recovery_left = 128;
    }
    *esr = now;
}

void bxcan_model_quiet(bxcan_model_t *m, unsigned times) {
    if ((m->reg[IDX(ESR)] & BXCAN_ESR_BOFF) == 0U || !m->recovery_armed ||
        (m->reg[IDX(MSR)] & BXCAN_MSR_INAK) != 0U) {
        return; /* not bus-off, not asked, or not listening */
    }
    m->recovery_left -= (times < m->recovery_left) ? times : m->recovery_left;
    if (m->recovery_left == 0U) {
        bxcan_model_set_counters(m, 0, 0);
    }
}

unsigned bxcan_model_irq_lines(const bxcan_model_t *m) {
    const uint32_t ier = m->reg[IDX(IER)];
    const uint32_t tsr = m->reg[IDX(TSR)];
    const uint32_t rfr = m->reg[IDX(RF0R)];
    const uint32_t rqcp = BXCAN_TSR_RQCP(0U) | BXCAN_TSR_RQCP(1U) | BXCAN_TSR_RQCP(2U);
    unsigned lines = 0;
    if ((ier & BXCAN_IER_TMEIE) != 0U && (tsr & rqcp) != 0U) {
        lines |= BXM_IRQ_TX;
    }
    if (((ier & BXCAN_IER_FMPIE0) != 0U && m->fifo_n > 0U) ||
        ((ier & BXCAN_IER_FOVIE0) != 0U && (rfr & BXCAN_RFR_FOVR) != 0U)) {
        lines |= BXM_IRQ_RX0;
    }
    /* EWGIE, EPVIE and BOFIE sit at the flag's position plus 8. Treating the flags as a level
     * is the harsher reading of the manual: a handler that only clears ERRI loops for ever. */
    if ((ier & BXCAN_IER_ERRIE) != 0U && ((ier >> 8U) & m->reg[IDX(ESR)] & 7U) != 0U) {
        lines |= BXM_IRQ_SCE;
    }
    return lines;
}

/* ------------------------------------------------------ register accesses */

static void step_mode(bxcan_model_t *m) {
    uint32_t *msr = &m->reg[IDX(MSR)];
    const bool want_init = (m->reg[IDX(MCR)] & BXCAN_MCR_INRQ) != 0U;
    const bool want_sleep = (m->reg[IDX(MCR)] & BXCAN_MCR_SLEEP) != 0U;
    const bool is_init = (*msr & BXCAN_MSR_INAK) != 0U;
    if (want_sleep || (want_init == is_init && (*msr & BXCAN_MSR_SLAK) == 0U)) {
        return;
    }
    if (!want_init && m->bus_stuck_dominant) {
        return;
    }
    if (m->mode_left > 0U) {
        m->mode_left--;
        return;
    }
    *msr &= ~(BXCAN_MSR_INAK | BXCAN_MSR_SLAK);
    if (want_init) {
        *msr |= BXCAN_MSR_INAK;
    } else {
        m->recovery_armed = true;
    }
}

static uint32_t model_read(bxcan_model_t *m, size_t idx) {
    if (m->dead) {
        return 0;
    }
    if (idx == IDX(MSR)) {
        step_mode(m);
    } else if (idx == IDX(RF0R)) {
        if ((m->reg[idx] & BXCAN_RFR_RFOM) != 0U) {
            if (m->release_left == 0U) {
                fifo_release(m);
            } else {
                m->release_left--;
            }
        }
        return m->reg[idx] | m->fifo_n;
    } else if (idx >= IDX(RX) && idx < IDX(RX) + 4U) {
        const uint32_t words[4] = {m->fifo[0].rir, m->fifo[0].rdtr, m->fifo[0].lo, m->fifo[0].hi};
        return words[idx - IDX(RX)];
    }
    return m->reg[idx];
}

static void write_rf0r(bxcan_model_t *m, uint32_t v) {
    m->reg[IDX(RF0R)] &= ~(v & RFR_W1C);
    if ((v & BXCAN_RFR_RFOM) != 0U && m->fifo_n > 0U) {
        m->reg[IDX(RF0R)] |= BXCAN_RFR_RFOM;
        m->release_left = m->release_delay;
    }
}

/* Writes that the manual forbids, or that the hardware ignores. */
static bool write_forbidden(const bxcan_model_t *m, size_t idx) {
    const bool finit = (m->reg[IDX(FMR)] & BXCAN_FMR_FINIT) != 0U;
    if (idx == IDX(ESR) || (idx >= IDX(RX) && idx < IDX(FMR))) {
        return true; /* read only here */
    }
    if (idx == IDX(BTR)) {
        return (m->reg[IDX(MSR)] & BXCAN_MSR_INAK) == 0U;
    }
    if (idx == IDX(FM1R) || idx == IDX(FS1R) || idx == IDX(FFA1R)) {
        return !finit;
    }
    if (idx >= IDX(BANK)) {
        const size_t bank = (idx - IDX(BANK)) / 2U;
        return !finit && (m->reg[IDX(FA1R)] & (1U << bank)) != 0U;
    }
    return false;
}

static void model_write(bxcan_model_t *m, size_t idx, uint32_t v) {
    if (m->dead) {
        return;
    }
    if (write_forbidden(m, idx)) {
        violation(m);
    } else if (idx == IDX(MSR)) {
        m->reg[idx] &= ~(v & (BXCAN_MSR_ERRI | BXCAN_MSR_WKUI | BXCAN_MSR_SLAKI));
    } else if (idx == IDX(TSR)) {
        write_tsr(m, v);
    } else if (idx == IDX(RF0R)) {
        write_rf0r(m, v);
    } else if (idx >= IDX(TX) && idx < IDX(RX)) {
        write_tx_box(m, idx, v);
    } else {
        m->reg[idx] = v;
        m->mode_left = (idx == IDX(MCR)) ? m->mode_delay : m->mode_left;
    }
}

uint32_t bxcan_rd(const volatile uint32_t *reg) {
    size_t idx = 0;
    bxcan_model_t *m = owner(reg, &idx);
    const uint32_t v = (m != NULL) ? model_read(m, idx) : 0U;
    after_access();
    return v;
}

/* cppcheck-suppress constParameterPointer ; on the chip this function writes through reg */
void bxcan_wr(volatile uint32_t *reg, uint32_t value) {
    size_t idx = 0;
    bxcan_model_t *m = owner(reg, &idx);
    if (m != NULL) {
        model_write(m, idx, value);
    }
    after_access();
}

/* --------------------------------------------------------------- the bus */

int bxcan_model_bus(bxcan_model_t *const *nodes, size_t n, can_frame_t *sent, bool *acked) {
    int winner = -1;
    uint32_t best = 0;
    for (size_t i = 0; i < n; i++) {
        const int b = bxcan_model_on_bus(nodes[i]) ? bxcan_model_next_box(nodes[i]) : -1;
        if (b >= 0 && (winner < 0 || box_key(nodes[i], b) < best)) {
            winner = (int)i;
            best = box_key(nodes[i], b);
        }
    }
    if (winner < 0) {
        return -1;
    }
    bxcan_model_t *tx = nodes[winner];
    const int box = bxcan_model_tx_start(tx);
    bxcan_model_box_frame(tx, box, sent);
    *acked = false;
    for (size_t i = 0; i < n; i++) {
        if (nodes[i] != tx && bxcan_model_on_bus(nodes[i])) {
            *acked = true; /* acknowledged by the controller, whatever its filters say */
            (void)bxcan_model_rx(nodes[i], sent);
        }
    }
    if (!*acked) {
        tx->reg[IDX(ESR)] = (tx->reg[IDX(ESR)] & ~(7U << 4U)) | (3U << 4U);
        /* A lone node climbs to error-passive and stays there: a passive node does not count a
         * missing ACK. So an unplugged node never goes bus-off. */
        if (tx->tec <= 127U) {
            bxcan_model_set_counters(tx, tx->tec + 8U, tx->rec);
        }
    } else if (tx->tec > 0U) {
        bxcan_model_set_counters(tx, tx->tec - 1U, tx->rec);
    }
    bxcan_model_tx_end(tx, box, *acked);
    return winner;
}
