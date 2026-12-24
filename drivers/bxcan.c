#include "bxcan.h"

#include <string.h>

#include "bxcan_port.h"

#define BANKS_PER_CAN 14U
#define IER_ERROR_BITS (BXCAN_IER_EWGIE | BXCAN_IER_EPVIE | BXCAN_IER_BOFIE)
#define IER_ALL                                                                                    \
    (BXCAN_IER_TMEIE | BXCAN_IER_FMPIE0 | BXCAN_IER_FOVIE0 | BXCAN_IER_ERRIE | IER_ERROR_BITS)

static void bump(bxcan_t *can, bxcan_counter_t which) {
    (void)atomic_fetch_add_explicit(&can->n[which], 1U, memory_order_relaxed);
}

/* ------------------------------------------------------------ bit timing */

static uint32_t distance(uint32_t a, uint32_t b) {
    return (a > b) ? (a - b) : (b - a);
}

cl_status_t bxcan_timing_calc(uint32_t pclk_hz, uint32_t bitrate, uint16_t sample_permille,
                              uint32_t max_error_ppm, bxcan_timing_t *out) {
    if (out == NULL) {
        return CL_ERR_ARG;
    }
    if (pclk_hz == 0U || bitrate == 0U || bitrate > 1000000U || sample_permille >= 1000U) {
        return CL_ERR_RANGE;
    }
    bool found = false;
    uint32_t best_ppm = 0;
    uint32_t best_miss = 0;
    /* From many quanta to few, and only a strictly better one replaces: more quanta win a tie. */
    for (uint32_t quanta = BXCAN_MAX_QUANTA; quanta >= BXCAN_MIN_QUANTA; quanta--) {
        const uint32_t per_step = bitrate * quanta; /* at most 25 million */
        const uint32_t brp = (uint32_t)(((uint64_t)pclk_hz + per_step / 2U) / per_step);
        if (brp == 0U || brp > 1024U) {
            continue;
        }
        /* rate = pclk / (brp * quanta). Error in ppm against bitrate, rounded up. */
        const uint64_t ideal = (uint64_t)per_step * brp;
        const uint64_t off = (pclk_hz > ideal) ? (pclk_hz - ideal) : (ideal - pclk_hz);
        const uint64_t ppm64 = (off * 1000000U + ideal - 1U) / ideal;
        if (ppm64 > max_error_ppm) {
            continue;
        }
        const uint32_t ppm = (uint32_t)ppm64;
        for (uint32_t ts2 = 2; ts2 <= 8U; ts2++) {
            if (ts2 + 2U > quanta || quanta - 1U - ts2 > 16U) {
                continue;
            }
            const uint32_t ts1 = quanta - 1U - ts2;
            const uint32_t sample = ((1U + ts1) * 1000U + quanta / 2U) / quanta;
            const uint32_t miss = distance(sample, sample_permille);
            if (miss > BXCAN_SAMPLE_TOLERANCE) {
                continue;
            }
            if (found && (ppm > best_ppm || (ppm == best_ppm && miss >= best_miss))) {
                continue;
            }
            found = true;
            best_ppm = ppm;
            best_miss = miss;
            out->prescaler = (uint16_t)brp;
            out->ts1 = (uint8_t)ts1;
            out->ts2 = (uint8_t)ts2;
            /* As much resynchronisation as allowed: it may not be longer than ts2. */
            out->sjw = (uint8_t)((ts2 < 4U) ? ts2 : 4U);
            out->bitrate = (uint32_t)(((uint64_t)pclk_hz + (uint64_t)brp * quanta / 2U) /
                                      ((uint64_t)brp * quanta));
            out->error_ppm = ppm;
            out->sample_permille = (uint16_t)sample;
        }
    }
    return found ? CL_OK : CL_ERR_RANGE;
}

static bool timing_ok(const bxcan_timing_t *t) {
    return t->prescaler >= 1U && t->prescaler <= 1024U && t->ts1 >= 1U && t->ts1 <= 16U &&
           t->ts2 >= 1U && t->ts2 <= 8U && t->sjw >= 1U && t->sjw <= 4U && t->sjw <= t->ts2;
}

static uint32_t timing_bits(const bxcan_timing_t *t) {
    return ((uint32_t)(t->prescaler - 1U) << BXCAN_BTR_BRP_POS) |
           ((uint32_t)(t->ts1 - 1U) << BXCAN_BTR_TS1_POS) |
           ((uint32_t)(t->ts2 - 1U) << BXCAN_BTR_TS2_POS) |
           ((uint32_t)(t->sjw - 1U) << BXCAN_BTR_SJW_POS);
}

/* --------------------------------------------------------------- filters */

/* Identifier and flags as TIR, RIR and the 32-bit filter registers want them. */
static uint32_t id_bits(uint32_t id, uint8_t flags) {
    const uint32_t rtr = ((flags & CAN_FLAG_RTR) != 0U) ? BXCAN_IR_RTR : 0U;
    if ((flags & CAN_FLAG_EXT) != 0U) {
        return (id << BXCAN_IR_EXID_POS) | BXCAN_IR_IDE | rtr;
    }
    return (id << BXCAN_IR_STID_POS) | rtr;
}

static uint32_t id_max(uint8_t flags) {
    return ((flags & CAN_FLAG_EXT) != 0U) ? CAN_ID_EXT_MASK : CAN_ID_STD_MASK;
}

static bool filter_ok(const bxcan_filter_t *f) {
    if (f->kind == BXCAN_FILTER_ALL) {
        return true;
    }
    return (f->kind == BXCAN_FILTER_MASK || f->kind == BXCAN_FILTER_PAIR) &&
           (f->flags & (uint8_t)(~(CAN_FLAG_EXT | CAN_FLAG_RTR))) == 0U &&
           f->id_a <= id_max(f->flags) && f->mask_or_id_b <= id_max(f->flags);
}

static void write_filters(const bxcan_cfg_t *cfg) {
    bxcan_regs_t *r = cfg->filter_regs;
    const uint32_t mine = ((1U << BANKS_PER_CAN) - 1U) << cfg->first_bank;
    /* FINIT stops reception on CAN1 and CAN2 while it is set. Keep the other bits of FMR:
     * they hold the split of the banks between the two. */
    bxcan_wr(&r->FMR, bxcan_rd(&r->FMR) | BXCAN_FMR_FINIT);
    bxcan_wr(&r->FA1R, bxcan_rd(&r->FA1R) & ~mine);
    bxcan_wr(&r->FS1R, bxcan_rd(&r->FS1R) | mine);    /* one 32-bit filter per bank */
    bxcan_wr(&r->FFA1R, bxcan_rd(&r->FFA1R) & ~mine); /* all into FIFO 0 */
    uint32_t lists = 0;
    uint32_t active = 0;
    for (size_t i = 0; i < cfg->nfilters; i++) {
        const bxcan_filter_t *f = &cfg->filters[i];
        const size_t bank = cfg->first_bank + i;
        uint32_t fr1 = 0;
        uint32_t fr2 = 0; /* FILTER_ALL: a mask of zeros compares nothing */
        if (f->kind == BXCAN_FILTER_PAIR) {
            fr1 = id_bits(f->id_a, f->flags);
            fr2 = id_bits(f->mask_or_id_b, f->flags);
            lists |= 1U << bank;
        } else if (f->kind == BXCAN_FILTER_MASK) {
            fr1 = id_bits(f->id_a, f->flags);
            /* Always compare IDE and RTR. Without IDE an 11-bit filter would also accept
             * 29-bit frames that start with the same bits. */
            fr2 = id_bits(f->mask_or_id_b, f->flags) | BXCAN_IR_IDE | BXCAN_IR_RTR;
        }
        bxcan_wr(&r->BANK[bank].FR1, fr1);
        bxcan_wr(&r->BANK[bank].FR2, fr2);
        active |= 1U << bank;
    }
    bxcan_wr(&r->FM1R, (bxcan_rd(&r->FM1R) & ~mine) | lists);
    bxcan_wr(&r->FA1R, bxcan_rd(&r->FA1R) | active);
    bxcan_wr(&r->FMR, bxcan_rd(&r->FMR) & ~BXCAN_FMR_FINIT);
}

/* ------------------------------------------------------------------ init */

/* Wait until (register & mask) == want. Two limits: the clock, and a count in case the clock
 * does not run. */
static cl_status_t wait_reg(const bxcan_t *can, const volatile uint32_t *reg, uint32_t mask,
                            uint32_t want) {
    const uint32_t start = can->cfg.now_ms(can->cfg.ctx);
    for (uint32_t spins = 0; spins < can->cfg.max_spins; spins++) {
        if ((bxcan_rd(reg) & mask) == want) {
            return CL_OK;
        }
        if (can->cfg.now_ms(can->cfg.ctx) - start >= can->cfg.timeout_ms) {
            break;
        }
    }
    return CL_ERR_TIMEOUT;
}

static bool cfg_ok(const bxcan_cfg_t *c) {
    if (c->regs == NULL || c->filter_regs == NULL || c->filters == NULL || c->rx_buf == NULL ||
        c->tx_buf == NULL || c->now_ms == NULL) {
        return false;
    }
    if (c->nfilters == 0U || c->nfilters > BANKS_PER_CAN ||
        (c->first_bank != 0U && c->first_bank != BANKS_PER_CAN)) {
        return false;
    }
    for (size_t i = 0; i < c->nfilters; i++) {
        if (!filter_ok(&c->filters[i])) {
            return false;
        }
    }
    return c->rx_cap != 0U && (c->rx_cap & (c->rx_cap - 1U)) == 0U && c->tx_cap != 0U &&
           c->tx_cap <= BXCAN_TXQ_MAX && c->timeout_ms >= 2U && c->max_spins != 0U &&
           timing_ok(&c->timing);
}

/* Frames are missing in front of, between or right behind those in the FIFO now. Mark them, and the
 * one after them if the gap is still open. It may mark one frame too many, never one too few. Call
 * it from an interrupt, or with interrupts off. */
static void mark_gap(bxcan_t *can, bool open) {
    const uint32_t held = bxcan_rd(&can->cfg.regs->RF0R) & BXCAN_RFR_FMP;
    const uint8_t n = (uint8_t)(held + (open ? 1U : 0U));
    can->rx_gap = (n > can->rx_gap) ? n : can->rx_gap;
}

/* Gives every drop its own number, so that a restart cannot repeat an old one. Main loop only,
 * shared by all controllers. */
static uint32_t drop_serial;

cl_status_t bxcan_init(bxcan_t *can, const bxcan_cfg_t *cfg) {
    if (can == NULL || cfg == NULL || !cfg_ok(cfg)) {
        return CL_ERR_ARG;
    }
    const bxcan_cfg_t c = *cfg; /* a copy: on a restart cfg may point into *can */
    bxcan_regs_t *r = c.regs;

    /* On a restart the interrupts are live. They must not run on a half cleared driver, so lock
     * them out. IER = 0 alone is not enough: one may already be waiting in the NVIC. If so, it
     * runs after the lock, finds nothing to do and returns. */
    const uint32_t irq = bxcan_irq_save();
    bxcan_wr(&r->IER, 0);
    memset(can, 0, sizeof(*can));
    can->tx_drops = ++drop_serial; /* *can may be uninitialised, so do not count in it */
    can->drop_why = CL_ERR_NO_ACK;
    can->cfg = c;
    can->rx.buf = c.rx_buf;
    can->rx.mask = (uint32_t)c.rx_cap - 1U;
    bxcan_irq_restore(irq);

    /* Frames of an earlier life must not go out later. No effect on an empty mailbox. */
    bxcan_wr(&r->TSR, BXCAN_TSR_ABRQ(0U) | BXCAN_TSR_ABRQ(1U) | BXCAN_TSR_ABRQ(2U));

    /* One write that sets INRQ and clears SLEEP: after reset the controller sleeps, and with
     * SLEEP still set it would not enter init mode. ABOM stays 0 (this driver decides about
     * bus-off), NART 0 (the hardware retries), TXFP 0 (mailboxes go by identifier), RFLM 0. */
    bxcan_wr(&r->MCR, BXCAN_MCR_DBF | BXCAN_MCR_INRQ);
    if (wait_reg(can, &r->MSR, BXCAN_MSR_INAK | BXCAN_MSR_SLAK, BXCAN_MSR_INAK) != CL_OK) {
        return CL_ERR_TIMEOUT;
    }

    /* A frame that was on the wire ends first, then its mailbox is empty too. */
    const uint32_t empty = BXCAN_TSR_TME(0U) | BXCAN_TSR_TME(1U) | BXCAN_TSR_TME(2U);
    if (wait_reg(can, &r->TSR, empty, empty) != CL_OK) {
        return CL_ERR_TIMEOUT;
    }

    const uint32_t btr = timing_bits(&c.timing) | (c.loopback ? BXCAN_BTR_LBKM : 0U) |
                         (c.silent ? BXCAN_BTR_SILM : 0U);
    bxcan_wr(&r->BTR, btr);
    if (bxcan_rd(&r->BTR) != btr) {
        return CL_ERR_DEVICE;
    }
    write_filters(&c);
    /* Now nothing arrives. The FIFO may hold frames from before, and the ring was emptied. */
    mark_gap(can, true);
    bxcan_wr(&r->TSR, BXCAN_TSR_RQCP(0U) | BXCAN_TSR_RQCP(1U) | BXCAN_TSR_RQCP(2U));
    bxcan_wr(&r->RF0R, BXCAN_RFR_FULL | BXCAN_RFR_FOVR);
    bxcan_wr(&r->MSR, BXCAN_MSR_ERRI | BXCAN_MSR_WKUI | BXCAN_MSR_SLAKI);

    /* Leave init mode. INAK only clears after 11 recessive bits in a row on the RX pin. */
    bxcan_wr(&r->MCR, BXCAN_MCR_DBF);
    if (wait_reg(can, &r->MSR, BXCAN_MSR_INAK, 0) != CL_OK) {
        bxcan_wr(&r->MCR, BXCAN_MCR_DBF | BXCAN_MCR_INRQ);
        return CL_ERR_TIMEOUT;
    }
    /* If this was called during bus-off, leaving init mode only started the recovery. */
    const bool off = (bxcan_rd(&r->ESR) & BXCAN_ESR_BOFF) != 0U;
    can->state = off ? BXCAN_REC_LISTEN : BXCAN_RUNNING;
    bxcan_wr(&r->IER, IER_ALL);
    return CL_OK;
}

/* -------------------------------------------------------------- transmit
 *
 * Frames wait in cfg.tx_buf, most urgent first. Three rules decide what is in the mailboxes:
 *
 * 1. Fill free mailboxes from the front of the queue. The hardware sends the lowest
 *    identifier of the three first.
 * 2. Never two frames with the same identifier in the mailboxes. The hardware breaks that tie
 *    by mailbox number, not by age, so the second could overtake the first. ISO-TP sends
 *    a whole message with one identifier and would arrive scrambled.
 * 3. If all three are taken by less urgent frames, the urgent one would have to wait for the
 *    whole bus to let one of them through (priority inversion). So abort the least urgent
 *    mailbox. Its frame goes back into the queue, in its old place.
 *
 * Everything here runs with interrupts off or inside an interrupt.
 */

/* The arbitration field as one number, first wire bit on top (as in src/can_bus.c). */
static uint32_t arbitration_key(const bxcan_msg_t *m) {
    const uint32_t rtr = ((m->flags & CAN_FLAG_RTR) != 0U) ? 1U : 0U;
    if ((m->flags & CAN_FLAG_EXT) == 0U) {
        return (m->id << 21U) | (rtr << 20U);
    }
    return ((m->id >> 18U) << 21U) | (3U << 19U) | ((m->id & 0x3FFFFU) << 1U) | rtr;
}

/* Frames that may still need a place in the queue. */
static size_t tx_pending(const bxcan_t *can) {
    size_t n = can->queued;
    for (unsigned m = 0; m < BXCAN_MAILBOXES; m++) {
        n += (can->slot[m].busy && !can->slot[m].discard) ? 1U : 0U;
    }
    return n;
}

/* Keep the queue sorted by key, then by age. The caller made sure there is room. */
static void queue_insert(bxcan_t *can, const bxcan_msg_t *msg, uint32_t key, uint32_t seq) {
    bxcan_tx_entry_t *q = can->cfg.tx_buf;
    size_t pos = can->queued;
    while (pos > 0U) {
        const bxcan_tx_entry_t *before = &q[pos - 1U];
        const bool before_first =
            before->key < key || (before->key == key && (int32_t)(before->seq - seq) < 0);
        if (before_first) {
            break;
        }
        q[pos] = *before;
        pos--;
    }
    q[pos].msg = *msg;
    q[pos].key = key;
    q[pos].seq = seq;
    can->queued++;
}

static void queue_remove(bxcan_t *can, size_t pos) {
    bxcan_tx_entry_t *q = can->cfg.tx_buf;
    can->queued--;
    for (size_t i = pos; i < can->queued; i++) {
        q[i] = q[i + 1U];
    }
}

static bool key_in_mailbox(const bxcan_t *can, uint32_t key) {
    for (unsigned m = 0; m < BXCAN_MAILBOXES; m++) {
        if (can->slot[m].busy && can->slot[m].key == key) {
            return true;
        }
    }
    return false;
}

static uint32_t word_of(const uint8_t *b) {
    return (uint32_t)b[0] | ((uint32_t)b[1] << 8U) | ((uint32_t)b[2] << 16U) |
           ((uint32_t)b[3] << 24U);
}

static void load_mailbox(bxcan_t *can, unsigned m, const bxcan_tx_entry_t *e) {
    bxcan_slot_t *s = &can->slot[m];
    s->msg = e->msg;
    s->key = e->key;
    s->seq = e->seq;
    s->busy = true;
    s->aborting = false;
    s->discard = false;
    bxcan_tx_mailbox_t *box = &can->cfg.regs->TX[m];
    const uint32_t tir = id_bits(e->msg.id, e->msg.flags);
    bxcan_wr(&box->TDTR, e->msg.len);
    bxcan_wr(&box->TDLR, word_of(&e->msg.data[0]));
    bxcan_wr(&box->TDHR, word_of(&e->msg.data[4]));
    bxcan_wr(&box->TIR, tir | BXCAN_IR_TXRQ); /* last: from here the hardware owns it */
}

static void tx_pump(bxcan_t *can) {
    const bxcan_tx_entry_t *q = can->cfg.tx_buf;
    size_t pos = 0;
    while (pos < can->queued) {
        if (key_in_mailbox(can, q[pos].key)) {
            pos++; /* rule 2 */
            continue;
        }
        const uint32_t tsr = bxcan_rd(&can->cfg.regs->TSR);
        unsigned freebox = BXCAN_MAILBOXES;
        unsigned worst = BXCAN_MAILBOXES;
        bool aborting = false;
        for (unsigned m = 0; m < BXCAN_MAILBOXES; m++) {
            const bxcan_slot_t *s = &can->slot[m];
            if (!s->busy) {
                if ((tsr & BXCAN_TSR_TME(m)) != 0U && freebox == BXCAN_MAILBOXES) {
                    freebox = m;
                }
                continue;
            }
            aborting = aborting || s->aborting;
            if (worst == BXCAN_MAILBOXES || s->key > can->slot[worst].key) {
                worst = m;
            }
        }
        if (freebox < BXCAN_MAILBOXES) {
            const bxcan_tx_entry_t e = q[pos];
            queue_remove(can, pos);
            load_mailbox(can, freebox, &e);
            continue; /* the same position now holds the next frame */
        }
        /* rule 3. One abort at a time: its interrupt calls this function again. */
        if (!aborting && worst < BXCAN_MAILBOXES && q[pos].key < can->slot[worst].key) {
            can->slot[worst].aborting = true;
            /* Only this bit. The other bits of TSR ignore a 0 but act on a 1. */
            bxcan_wr(&can->cfg.regs->TSR, BXCAN_TSR_ABRQ(worst));
        }
        return;
    }
}

void bxcan_irq_tx(bxcan_t *can) {
    bxcan_regs_t *r = can->cfg.regs;
    const uint32_t tsr = bxcan_rd(&r->TSR);
    for (unsigned m = 0; m < BXCAN_MAILBOXES; m++) {
        if ((tsr & BXCAN_TSR_RQCP(m)) == 0U) {
            continue;
        }
        bxcan_wr(&r->TSR, BXCAN_TSR_RQCP(m)); /* also clears TXOK, which we have in tsr */
        bxcan_slot_t *s = &can->slot[m];
        if (!s->busy) {
            continue;
        }
        s->busy = false;
        /* An abort can lose the race against the end of the frame. TXOK tells. Putting a frame
         * back that did go out would send it twice. */
        if ((tsr & BXCAN_TSR_TXOK(m)) != 0U) {
            bump(can, BXCAN_N_TX_OK);
        } else if (s->discard) {
            bump(can, BXCAN_N_DISCARDED);
        } else {
            queue_insert(can, &s->msg, s->key, s->seq);
            bump(can, BXCAN_N_REQUEUED);
        }
    }
    tx_pump(can);
}

cl_status_t bxcan_send(bxcan_t *can, const can_frame_t *f) {
    if (can == NULL || f == NULL) {
        return CL_ERR_ARG;
    }
    if ((f->flags & (uint8_t)(~(CAN_FLAG_EXT | CAN_FLAG_RTR))) != 0U ||
        f->len > CAN_MAX_DATA_CLASSIC || f->id > id_max(f->flags)) {
        return CL_ERR_RANGE;
    }
    if (can->state == BXCAN_OFF) {
        return CL_ERR_STATE;
    }
    if (can->state != BXCAN_RUNNING || (bxcan_rd(&can->cfg.regs->ESR) & BXCAN_ESR_BOFF) != 0U) {
        return CL_ERR_BUS_OFF;
    }
    bxcan_msg_t msg = {.id = f->id, .flags = f->flags, .len = f->len, .data = {0}};
    if ((f->flags & CAN_FLAG_RTR) == 0U) {
        memcpy(msg.data, f->data, f->len);
    }
    cl_status_t st = CL_ERR_BUSY;
    const uint32_t irq = bxcan_irq_save();
    if (tx_pending(can) < can->cfg.tx_cap) {
        queue_insert(can, &msg, arbitration_key(&msg), can->next_seq);
        can->next_seq++;
        tx_pump(can);
        st = CL_OK;
    }
    bxcan_irq_restore(irq);
    return st;
}

bool bxcan_tx_has(const bxcan_t *can, uint32_t id, uint8_t flags) {
    const bxcan_msg_t probe = {.id = id, .flags = flags};
    const uint32_t key = arbitration_key(&probe);
    const uint32_t irq = bxcan_irq_save();
    bool found = key_in_mailbox(can, key);
    for (size_t i = 0; i < can->queued && !found; i++) {
        found = can->cfg.tx_buf[i].key == key;
    }
    bxcan_irq_restore(irq);
    return found;
}

bool bxcan_tx_idle(const bxcan_t *can) {
    const uint32_t irq = bxcan_irq_save();
    bool idle = can->queued == 0U;
    for (unsigned m = 0; m < BXCAN_MAILBOXES; m++) {
        idle = idle && !can->slot[m].busy;
    }
    bxcan_irq_restore(irq);
    return idle;
}

static void drop_all(bxcan_t *can, cl_status_t why) {
    const uint32_t irq = bxcan_irq_save();
    /* A flush that finds nothing does no harm. Bus-off does: we may have missed an answer. */
    if (why == CL_ERR_BUS_OFF || tx_pending(can) != 0U) {
        can->tx_drops = ++drop_serial;
        can->drop_why = why;
    }
    for (; can->queued > 0U; can->queued--) {
        bump(can, BXCAN_N_DISCARDED);
    }
    uint32_t abort_bits = 0;
    for (unsigned m = 0; m < BXCAN_MAILBOXES; m++) {
        if (can->slot[m].busy) {
            can->slot[m].aborting = true;
            can->slot[m].discard = true;
            abort_bits |= BXCAN_TSR_ABRQ(m);
        }
    }
    if (abort_bits != 0U) {
        bxcan_wr(&can->cfg.regs->TSR, abort_bits);
    }
    bxcan_irq_restore(irq);
}

void bxcan_tx_flush(bxcan_t *can) {
    drop_all(can, CL_ERR_NO_ACK);
}

/* --------------------------------------------------------------- receive */

static void read_mailbox(const bxcan_rx_mailbox_t *box, bxcan_msg_t *m) {
    const uint32_t rir = bxcan_rd(&box->RIR);
    const uint32_t dlc = bxcan_rd(&box->RDTR) & BXCAN_DTR_DLC;
    const uint32_t word[2] = {bxcan_rd(&box->RDLR), bxcan_rd(&box->RDHR)};
    m->flags = 0;
    if ((rir & BXCAN_IR_IDE) != 0U) {
        m->flags |= CAN_FLAG_EXT;
        m->id = rir >> BXCAN_IR_EXID_POS;
    } else {
        m->id = rir >> BXCAN_IR_STID_POS;
    }
    if ((rir & BXCAN_IR_RTR) != 0U) {
        m->flags |= CAN_FLAG_RTR;
    }
    m->len = (uint8_t)((dlc > 8U) ? 8U : dlc); /* 9 to 15 are legal on the wire and mean 8 */
    for (unsigned i = 0; i < 8U; i++) {
        const bool used = i < m->len && (m->flags & CAN_FLAG_RTR) == 0U;
        m->data[i] = (uint8_t)(used ? (word[i / 4U] >> (8U * (i % 4U))) : 0U);
    }
}

void bxcan_irq_rx0(bxcan_t *can) {
    bxcan_regs_t *r = can->cfg.regs;
    /* At most one FIFO full per call. If more arrived meanwhile the interrupt line is still
     * high and we come back, but other interrupts get a turn. */
    for (unsigned i = 0; i < BXCAN_FIFO_DEPTH; i++) {
        const uint32_t rfr = bxcan_rd(&r->RF0R);
        if ((rfr & BXCAN_RFR_FOVR) != 0U) {
            bump(can, BXCAN_N_OVERRUN);
            mark_gap(can, false); /* one of those in the FIFO took the place of a lost one */
            bxcan_wr(&r->RF0R, BXCAN_RFR_FOVR);
        }
        if ((rfr & BXCAN_RFR_FMP) == 0U || (rfr & BXCAN_RFR_RFOM) != 0U) {
            return; /* empty, or the hardware is still moving the next message up */
        }
        bxcan_msg_t m;
        read_mailbox(&r->RX[0], &m);
        m.after_gap = can->rx_gap > 0U;
        if (m.after_gap) {
            can->rx_gap--;
        }
        const bool stored = bxcan_ring_push(&can->rx, &m);
        bump(can, stored ? BXCAN_N_RX : BXCAN_N_RING_FULL);
        if (!stored && can->rx_gap == 0U) {
            can->rx_gap = 1; /* this one is missing in front of the next */
        }
        /* Write the one bit, do not use |=. FULL and FOVR read as 1 when set, and writing that
         * 1 back would clear an overrun that nobody has counted. */
        bxcan_wr(&r->RF0R, BXCAN_RFR_RFOM);
    }
}

cl_status_t bxcan_recv(bxcan_t *can, can_frame_t *out) {
    if (can == NULL || out == NULL) {
        return CL_ERR_ARG;
    }
    if (can->state == BXCAN_OFF) {
        return CL_ERR_STATE;
    }
    bxcan_msg_t m;
    if (!bxcan_ring_pop(&can->rx, &m)) {
        return CL_AGAIN;
    }
    memset(out, 0, sizeof(*out));
    out->id = m.id;
    out->flags = m.flags;
    out->len = m.len;
    memcpy(out->data, m.data, sizeof(m.data));
    can->rx_after_gap = m.after_gap;
    return CL_OK;
}

/* ------------------------------------------------------ errors and bus-off */

void bxcan_irq_sce(bxcan_t *can) {
    bxcan_regs_t *r = can->cfg.regs;
    /* Clear first, then look. The other way round, an error that comes in between is lost. */
    bxcan_wr(&r->MSR, BXCAN_MSR_ERRI);
    const uint32_t esr = bxcan_rd(&r->ESR);
    const uint32_t ier = bxcan_rd(&r->IER);
    uint32_t seen = 0;
    if ((esr & BXCAN_ESR_EWGF) != 0U && (ier & BXCAN_IER_EWGIE) != 0U) {
        seen |= BXCAN_IER_EWGIE;
        bump(can, BXCAN_N_WARNING);
    }
    if ((esr & BXCAN_ESR_EPVF) != 0U && (ier & BXCAN_IER_EPVIE) != 0U) {
        seen |= BXCAN_IER_EPVIE;
        bump(can, BXCAN_N_PASSIVE);
    }
    if ((esr & BXCAN_ESR_BOFF) != 0U && (ier & BXCAN_IER_BOFIE) != 0U) {
        seen |= BXCAN_IER_BOFIE;
        bump(can, BXCAN_N_BUS_OFF);
    }
    /* The error flags stay on for as long as the counters are high. Switch off what was
     * reported, so it cannot fire again and again. bxcan_poll switches it back on when the
     * flag has gone. */
    bxcan_wr(&r->IER, ier & ~seen);
}

static void rearm_error_interrupts(bxcan_t *can, uint32_t esr) {
    uint32_t arm = 0;
    arm |= ((esr & BXCAN_ESR_EWGF) == 0U) ? BXCAN_IER_EWGIE : 0U;
    arm |= ((esr & BXCAN_ESR_EPVF) == 0U) ? BXCAN_IER_EPVIE : 0U;
    arm |= ((esr & BXCAN_ESR_BOFF) == 0U) ? BXCAN_IER_BOFIE : 0U;
    bxcan_regs_t *r = can->cfg.regs;
    const uint32_t irq = bxcan_irq_save(); /* the SCE interrupt changes IER too */
    const uint32_t ier = bxcan_rd(&r->IER);
    if ((ier | arm) != ier) {
        bxcan_wr(&r->IER, ier | arm);
    }
    bxcan_irq_restore(irq);
}

cl_status_t bxcan_poll(bxcan_t *can) {
    if (can == NULL) {
        return CL_ERR_ARG;
    }
    if (can->state == BXCAN_OFF) {
        return CL_ERR_STATE;
    }
    bxcan_regs_t *r = can->cfg.regs;
    const uint32_t now = can->cfg.now_ms(can->cfg.ctx);
    const uint32_t esr = bxcan_rd(&r->ESR);
    const uint32_t msr = bxcan_rd(&r->MSR);
    rearm_error_interrupts(can, esr);

    switch (can->state) {
    case BXCAN_RUNNING:
        if ((esr & BXCAN_ESR_BOFF) != 0U) {
            /* Old frames must not go out seconds later, after the recovery. */
            drop_all(can, CL_ERR_BUS_OFF);
            const uint32_t irq = bxcan_irq_save();
            mark_gap(can, true); /* a node that is off the bus hears nothing */
            bxcan_irq_restore(irq);
            can->recover_asked = false;
            can->since_ms = now;
            can->state = BXCAN_BUS_OFF;
        }
        break;
    case BXCAN_BUS_OFF:
        if ((can->cfg.auto_recover || can->recover_asked) &&
            now - can->since_ms >= can->cfg.recover_wait_ms) {
            /* With ABOM = 0 the hardware counts only after init mode was entered and left. */
            bxcan_wr(&r->MCR, BXCAN_MCR_DBF | BXCAN_MCR_INRQ);
            can->since_ms = now;
            can->state = BXCAN_REC_ENTER;
        }
        break;
    case BXCAN_REC_ENTER:
        if ((msr & BXCAN_MSR_INAK) != 0U) {
            /* Leave at once: in init mode the controller does not listen, so it cannot count. */
            bxcan_wr(&r->MCR, BXCAN_MCR_DBF);
            can->state = BXCAN_REC_LISTEN;
        } else if (now - can->since_ms >= can->cfg.timeout_ms) {
            can->since_ms = now; /* no answer: pause and try again */
            can->state = BXCAN_BUS_OFF;
        }
        break;
    case BXCAN_REC_LISTEN:
        /* No time limit. A stuck bus never gets here, and trying again would not help. */
        if ((msr & BXCAN_MSR_INAK) == 0U && (esr & BXCAN_ESR_BOFF) == 0U) {
            can->state = BXCAN_RUNNING;
            bump(can, BXCAN_N_RECOVERED);
        }
        break;
    case BXCAN_OFF:
    default:
        break;
    }
    if (can->state == BXCAN_RUNNING) {
        return CL_OK;
    }
    return (can->state == BXCAN_BUS_OFF) ? CL_ERR_BUS_OFF : CL_AGAIN;
}

cl_status_t bxcan_recover(bxcan_t *can) {
    if (can == NULL) {
        return CL_ERR_ARG;
    }
    if (can->state != BXCAN_BUS_OFF) {
        return CL_ERR_STATE;
    }
    can->recover_asked = true;
    return CL_OK;
}

bxcan_errors_t bxcan_errors(const bxcan_t *can) {
    const uint32_t esr = bxcan_rd(&can->cfg.regs->ESR); /* one read: all fields fit together */
    const bxcan_errors_t e = {
        .tec = (uint8_t)(esr >> BXCAN_ESR_TEC_POS),
        .rec = (uint8_t)(esr >> BXCAN_ESR_REC_POS),
        .last_error = (uint8_t)((esr >> BXCAN_ESR_LEC_POS) & BXCAN_ESR_LEC_MASK),
        .warning = (esr & BXCAN_ESR_EWGF) != 0U,
        .passive = (esr & BXCAN_ESR_EPVF) != 0U,
        .bus_off = (esr & BXCAN_ESR_BOFF) != 0U,
    };
    return e;
}

static uint32_t counter(const bxcan_t *can, bxcan_counter_t which) {
    return atomic_load_explicit(&can->n[which], memory_order_relaxed);
}

bxcan_stats_t bxcan_get_stats(const bxcan_t *can) {
    const bxcan_stats_t s = {
        .rx_frames = counter(can, BXCAN_N_RX),
        .rx_overruns = counter(can, BXCAN_N_OVERRUN),
        .rx_ring_full = counter(can, BXCAN_N_RING_FULL),
        .tx_ok = counter(can, BXCAN_N_TX_OK),
        .tx_requeued = counter(can, BXCAN_N_REQUEUED),
        .tx_discarded = counter(can, BXCAN_N_DISCARDED),
        .irq_warning = counter(can, BXCAN_N_WARNING),
        .irq_passive = counter(can, BXCAN_N_PASSIVE),
        .irq_bus_off = counter(can, BXCAN_N_BUS_OFF),
        .recoveries = counter(can, BXCAN_N_RECOVERED),
    };
    return s;
}
