/* Tries to break the ISO-TP layer on the bxCAN driver (make isotp-adversary).
 *
 * Two nodes on the fake controller (models/bxcan_model.c) send each other messages, both at
 * once, while random things go wrong. Each seed is one run and always gives the same run:
 *
 *   isotp_adversary <first seed> <number of seeds> [stop]
 *
 * With "stop" it ends at the first broken rule (tools/bxcan_mutants.py --adversary).
 *
 * The wire moves and interrupts run after any register access of the driver. This program looks
 * at the frames on the wire by itself and cuts the messages into frames with its own code.
 *
 * Rules checked in every run:
 *   ok_but_not_acknowledged  CL_OK: each frame of the message was acknowledged, once, in order
 *   wrong_frame_on_the_wire  a node sends exactly the frames of its message, in order
 *   ok_but_not_delivered     CL_OK: the other program got the message, or one of the reasons in
 *                            reason_t happened in between. ISO-TP has no answer from the receiving
 *                            program, so "CL_OK means delivered" alone is not true and cannot be.
 *   pause_too_short          the pause (STmin) that the receiver asked for is on the wire, from the
 *                            end of one consecutive frame to the start of the next
 *   bad_data_delivered       every message handed to the program is one that was sent, whole
 *   delivered_again          in the order of sending, and twice only after a repeated frame
 *   send_never_ends          also while the faults last, a send ends when nothing moves any more
 *   hang                     when the faults stop, every send and receive ends
 *   dead_afterwards          and then a message goes through each way
 *   failed_without_a_fault   in a run without faults no send may fail
 * and a few smaller ones, see broken(). It exits with 1 if a rule was broken.
 *
 * It has never been compared with a real CAN bus.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bxcan.h"
#include "bxcan_isotp.h"
#include "bxcan_model.h"

#define NODES 2U
#define MAX_SENDS 200U /* per node and run: byte 0 of a message is its number */
#define CHAOS_MS 1000U
#define CALM_MS 20000U
#define TIMEOUT_MS 100U
#define GUARD 8U
#define GUARD_BYTE 0xA5U
#define REPORTS_PER_RULE 5U
#define MAX_RULES 20U
#define TRACE 300U

/* Why a message can be missing although its sender said CL_OK. */
typedef enum {
    WHY_TOO_LONG = 0, /* longer than the receive buffer */
    WHY_LOST,         /* acknowledged, then lost in a full FIFO or a full ring */
    WHY_RESTART,      /* the receiver called bxcan_init or isotp_init */
    WHY_ABSENT,       /* the receiver was off the bus, or a third node acknowledged for it */
    WHY_REPEATED,     /* a CAN frame came twice, so the sequence number was wrong */
    WHY_BUSY,         /* the program had not taken the message before */
    WHY_GAVE_UP,      /* the receiver ran into its timeout, the sender did not know */
    WHY_COUNT
} reason_t;

static const char *const why_text[WHY_COUNT] = {
    "message longer than the receive buffer",
    "frame lost in a full FIFO or ring",
    "receiver restarted its driver or ISO-TP",
    "receiver was off the bus",
    "CAN frame repeated on the wire",
    "receiving program had not taken the last message",
    "receiver timed out first",
};

typedef struct {
    size_t len;
    bool ok;
    bool delivered;
    unsigned flushes; /* on both sides before it: a flush takes the peer's flow control too */
    bool repeated;    /* it is a single frame, and that came twice */
    uint32_t before[WHY_COUNT]; /* the counters of the receiver when the send began */
} message_t;

typedef struct {
    bxcan_model_t hw;
    bxcan_t can;
    bxcan_cfg_t cfg;
    bxcan_msg_t ring[64];
    bxcan_tx_entry_t queue[BXCAN_TXQ_MAX];
    isotp_t tp;
    bxcan_isotp_t link;
    uint8_t rx_buf[ISOTP_MAX_MESSAGE + GUARD];
    size_t rx_cap;
    /* as a sender */
    uint8_t data[ISOTP_MAX_MESSAGE];
    message_t msg[MAX_SENDS + 1U];
    unsigned started;
    unsigned judged;
    bool running;
    bool cf_sent;         /* the last frame of a message on the wire was a consecutive frame */
    uint32_t cf_end;      /* when it ended */
    unsigned acked;       /* frames of the newest message that were acknowledged */
    unsigned quiet_polls; /* polls since the last sign of life of the running send */
    uint32_t quiet_from;  /* time of the first of them */
    /* as a receiver */
    int last; /* number of the last message delivered */
    uint32_t why[WHY_COUNT];
    uint32_t old_ring_full; /* counted before the last restart */
    uint32_t old_dropped;
    unsigned stalled;     /* ms until the main loop runs again */
    unsigned irq_stalled; /* ms until interrupts run again */
    unsigned flushes;
} side_t;

/* How often things happen, out of 1000. */
typedef struct {
    bool clean;
    bool witness; /* a third node that acknowledges everything */
    bool sloppy;  /* the program does not flush after a timeout */
    unsigned error;
    unsigned repeat;
    unsigned bus_off;
    unsigned flush;
    unsigned restart;
    unsigned start_over;
    unsigned stall;
    unsigned irq_stall;
    unsigned unplug;
    unsigned other_frames;
    unsigned poll;
    unsigned take;
    unsigned send;
} plan_t;

/* The last things that happened, printed when a rule is broken for the first time. */
typedef struct {
    uint32_t ms;
    unsigned node;
    const char *what;
    unsigned long value;
} event_t;

typedef struct {
    unsigned long runs, clean_runs, sends, ok, failed, delivered, missing[WHY_COUNT];
    unsigned long bus_offs, flushes, restarts, start_overs, unplugs, stalls, wraps, both, errors;
    unsigned long pauses, broken;
} totals_t;

static side_t side[NODES];
static plan_t plan;
static totals_t total;
static uint32_t seed;
static uint32_t rng;
static uint32_t clock_ms;
static bool in_irq;
static const char *rules[MAX_RULES]; /* the rules broken so far */
static unsigned long times[MAX_RULES];
static bool run_broken;
static event_t trace[TRACE];
static unsigned long traced;
static unsigned unplugged; /* ms until the cable is back */
static int wire_owner;     /* node whose frame is on the wire, or -1 */
static int wire_box;
static uint32_t wire_from; /* when it began */

static const bxcan_filter_t accept_all[1] = {{.kind = BXCAN_FILTER_ALL}};

static uint32_t rnd(void) {
    rng ^= rng << 13U;
    rng ^= rng >> 17U;
    rng ^= rng << 5U;
    return rng;
}

static unsigned below(unsigned n) {
    return (unsigned)((rnd() >> 8U) % n);
}

static bool chance(unsigned per_mille) {
    return below(1000U) < per_mille;
}

static uint32_t fake_now(void *ctx) {
    (void)ctx;
    return clock_ms;
}

static unsigned number_of(const side_t *s) {
    return (s == &side[0]) ? 0U : 1U;
}

static side_t *peer_of(const side_t *s) {
    return &side[1U - number_of(s)];
}

static void note(const side_t *s, const char *what, unsigned long value) {
    const event_t e = {.ms = clock_ms, .node = number_of(s), .what = what, .value = value};
    trace[traced % TRACE] = e;
    traced++;
}

static void note_frame(const side_t *s, const char *what, const can_frame_t *f) {
    if (f->id == s->tp.cfg.tx_id) {
        note(s, what, ((unsigned long)f->data[0] << 8U) | f->data[1]);
    }
}

static void print_trace(void) {
    for (unsigned long i = (traced > TRACE) ? traced - TRACE : 0U; i < traced; i++) {
        const event_t *e = &trace[i % TRACE];
        (void)printf("    %10lu node %u %s %lu (0x%04lx)\n", (unsigned long)e->ms, e->node, e->what,
                     e->value, e->value);
    }
    for (unsigned n = 0; n < NODES; n++) {
        (void)printf("    node %u: block size %u, STmin %u, ring %u, queue %u, buffer %u\n", n,
                     (unsigned)side[n].tp.cfg.block_size, (unsigned)side[n].tp.cfg.stmin,
                     (unsigned)side[n].cfg.rx_cap, (unsigned)side[n].cfg.tx_cap,
                     (unsigned)side[n].rx_cap);
    }
}

/* Only the first broken rule of a run is reported. The run then stops. */
static void broken(const char *rule, const side_t *s) {
    if (run_broken) {
        return;
    }
    run_broken = true;
    total.broken++;
    unsigned i = 0;
    while (i < MAX_RULES - 1U && rules[i] != NULL && strcmp(rules[i], rule) != 0) {
        i++;
    }
    rules[i] = rule;
    times[i]++;
    if (times[i] <= REPORTS_PER_RULE) {
        (void)printf("FAIL %s: seed %lu, node %u, message %u, last result %s\n", rule,
                     (unsigned long)seed, number_of(s), s->started,
                     cl_status_str(isotp_tx_result(&s->tp)));
    }
    if (times[i] == 1U) {
        print_trace();
    }
}

/* ---- what the messages look like ---- */

static uint8_t payload(const side_t *s, unsigned number, size_t pos) {
    if (pos == 0U) {
        return (uint8_t)number;
    }
    uint32_t x = seed * 2654435761U + number_of(s) * 97U + number * 40503U + (uint32_t)pos;
    x ^= x >> 15U;
    x *= 2246822519U;
    x ^= x >> 13U;
    x *= 3266489917U;
    return (uint8_t)(x >> 24U);
}

static unsigned frames_needed(size_t len) {
    return (len <= 7U) ? 1U : 1U + (unsigned)(len / 7U); /* 6 bytes, then 7 each */
}

/* Frame k of a message, written from the standard's format and not with src/isotp.c. */
static void frame_of(const side_t *s, unsigned number, unsigned k, uint8_t out[8]) {
    const size_t len = s->msg[number].len;
    size_t pos = 0;
    unsigned head = 1;
    if (len <= 7U) {
        out[0] = (uint8_t)len;
    } else if (k == 0U) {
        out[0] = (uint8_t)(0x10U + len / 256U);
        out[1] = (uint8_t)(len % 256U);
        head = 2;
    } else {
        out[0] = (uint8_t)(0x20U + k % 16U);
        pos = 6U + 7U * ((size_t)k - 1U);
    }
    for (unsigned i = head; i < 8U; i++) {
        out[i] = (pos < len) ? payload(s, number, pos) : 0xCCU;
        pos++;
    }
}

/* ---- the wire ---- */

static uint32_t reason_count(const side_t *s, reason_t why) {
    if (why == WHY_LOST) {
        return s->why[why] + s->old_ring_full + bxcan_get_stats(&s->can).rx_ring_full;
    }
    return (why == WHY_BUSY) ? s->old_dropped + s->tp.rx_dropped : s->why[why];
}

/* The clock ticks once per ms, so a difference of n ticks can be a pause of just over n - 1 ms. */
static void check_pause(side_t *s, bool cf) {
    const uint32_t stmin = peer_of(s)->tp.cfg.stmin;
    if (cf && s->cf_sent && stmin > 0U) {
        total.pauses++;
        if (wire_from - s->cf_end <= stmin) {
            broken("pause_too_short", s);
        }
    }
    s->cf_sent = cf;
    s->cf_end = clock_ms;
}

static void frame_acknowledged(side_t *s, const can_frame_t *f) {
    if (f->id != s->tp.cfg.tx_id || (f->data[0] >> 4U) == 3U) {
        return; /* another frame of this node, or a flow control */
    }
    check_pause(s, (f->data[0] >> 4U) == 2U);
    if (s->started == 0U) {
        broken("frame_without_a_message", s);
        return;
    }
    const unsigned number = s->started - 1U;
    if (s->acked < frames_needed(s->msg[number].len)) {
        uint8_t want[8];
        frame_of(s, number, s->acked, want);
        if (f->len == 8U && memcmp(want, f->data, 8) == 0) {
            s->acked++;
            return;
        }
    }
    /* Frames of a message that failed may still go out, but only in front of the next one. */
    if (s->acked != 0U || number == 0U) {
        broken("wrong_frame_on_the_wire", s);
    }
}

static void arrives(side_t *to, const can_frame_t *f) {
    if (to->hw.fifo_n == 3U) {
        to->why[WHY_LOST]++;
        note(to, "FIFO overrun", to->why[WHY_LOST]);
    }
    (void)bxcan_model_rx(&to->hw, f);
}

static void count_error(side_t *s) {
    if (bxcan_model_on_bus(&s->hw)) {
        bxcan_model_set_counters(&s->hw, s->hw.tec + 8U, s->hw.rec);
        if (s->hw.tec > 255U) {
            total.bus_offs++;
            s->why[WHY_ABSENT]++;
        }
    }
}

static void wire_start(void) {
    uint32_t best = 0xFFFFFFFFU;
    for (unsigned n = 0; n < NODES; n++) {
        const int box = bxcan_model_on_bus(&side[n].hw) ? bxcan_model_next_box(&side[n].hw) : -1;
        if (box >= 0) {
            can_frame_t f;
            bxcan_model_box_frame(&side[n].hw, box, &f);
            if (f.id < best) {
                best = f.id;
                wire_owner = (int)n;
            }
        }
    }
    if (wire_owner >= 0) {
        wire_box = bxcan_model_tx_start(&side[wire_owner].hw);
        wire_from = clock_ms;
    }
}

static void wire_end(void) {
    side_t *s = &side[wire_owner];
    side_t *to = peer_of(s);
    wire_owner = -1;
    can_frame_t f;
    bxcan_model_box_frame(&s->hw, wire_box, &f);
    const bool heard = unplugged == 0U && bxcan_model_on_bus(&to->hw);
    if (chance(plan.bus_off) && bxcan_model_on_bus(&s->hw)) {
        bxcan_model_tx_end(&s->hw, wire_box, false);
        bxcan_model_set_counters(&s->hw, 256, 0);
        note(s, "bus-off", 0);
        total.bus_offs++;
        s->why[WHY_ABSENT]++;
    } else if (chance(plan.error)) {
        /* A bit error or a lost acknowledge: every node drops the frame, the sender repeats. */
        total.errors++;
        note_frame(s, "frame error", &f);
        bxcan_model_tx_end(&s->hw, wire_box, false);
        count_error(s);
    } else if (heard && chance(plan.repeat)) {
        /* An error in the very last bit: the receiver has the frame, the sender repeats it. */
        note_frame(s, "frame arrives, will be repeated", &f);
        arrives(to, &f);
        to->why[WHY_REPEATED]++;
        if (f.id == s->tp.cfg.tx_id && (f.data[0] >> 4U) == 0U) {
            s->msg[f.data[1]].repeated = true; /* the second byte is the message number */
        }
        bxcan_model_tx_end(&s->hw, wire_box, false);
        count_error(s);
    } else if (heard || (plan.witness && unplugged == 0U)) {
        note_frame(s, heard ? "frame" : "frame, not heard", &f);
        if (heard) {
            arrives(to, &f);
        } else {
            to->why[WHY_ABSENT]++;
        }
        frame_acknowledged(s, &f);
        s->quiet_polls = 0;
        bxcan_model_tx_end(&s->hw, wire_box, true);
        if (s->hw.tec > 0U && bxcan_model_on_bus(&s->hw)) {
            bxcan_model_set_counters(&s->hw, s->hw.tec - 1U, s->hw.rec);
        }
    } else {
        bxcan_model_tx_end(&s->hw, wire_box, false);
        if (s->hw.tec <= 127U) {
            count_error(s); /* a passive node does not count a missing acknowledge */
        }
    }
}

static void wire_step(void) {
    if (wire_owner < 0) {
        wire_start();
    } else {
        wire_end();
    }
}

static void serve(side_t *s) {
    unsigned calls = 0;
    while (s->irq_stalled == 0U && bxcan_model_irq_lines(&s->hw) != 0U) {
        const unsigned lines = bxcan_model_irq_lines(&s->hw);
        if ((lines & BXM_IRQ_TX) != 0U) {
            bxcan_irq_tx(&s->can);
        } else if ((lines & BXM_IRQ_RX0) != 0U) {
            bxcan_irq_rx0(&s->can);
        } else {
            bxcan_irq_sce(&s->can);
        }
        calls++;
        if (calls > 1000U) {
            broken("interrupt_never_ends", s);
            return;
        }
    }
}

static void serve_both(void) {
    if (!in_irq) {
        in_irq = true;
        serve(&side[0]);
        serve(&side[1]);
        in_irq = false;
    }
}

/* After each register access of the driver. */
static void on_access(void *ctx, bool irq_ok) {
    (void)ctx;
    if (below(8) == 0U) {
        wire_step();
    }
    if (irq_ok && below(2) == 0U) {
        serve_both();
    }
}

/* ---- the program on each node ---- */

static void restart(side_t *s) {
    total.restarts++;
    note(s, "restarts", 0);
    s->why[WHY_RESTART]++;
    s->old_ring_full += bxcan_get_stats(&s->can).rx_ring_full;
    (void)bxcan_init(&s->can, &s->cfg); /* if it fails, main_loop tries again */
}

static void flush(side_t *s) {
    total.flushes++;
    s->flushes++;
    note(s, "flushes", 0);
    bxcan_tx_flush(&s->can);
}

/* The program gives up what it is doing and sets ISO-TP up again. */
static void start_over(side_t *s) {
    total.start_overs++;
    s->why[WHY_RESTART]++;
    s->old_dropped += s->tp.rx_dropped;
    flush(s);
    note(s, "starts over", 0);
    const isotp_cfg_t c = s->tp.cfg;
    if (isotp_init(&s->tp, &c, s->rx_buf, s->rx_cap) != CL_OK) {
        broken("set_up_failed", s);
    }
    total.failed += s->running ? 1U : 0U;
    s->running = false;
}

static size_t random_length(void) {
    const unsigned r = below(100);
    if (r < 40U) {
        return 1U + below(7);
    }
    if (r < 75U) {
        return 8U + below(200);
    }
    return (r < 98U) ? 200U + below(500) : ISOTP_MAX_MESSAGE - below(3);
}

static void start_send(side_t *s, size_t len) {
    const unsigned number = s->started;
    message_t *m = &s->msg[number];
    const side_t *to = peer_of(s);
    m->len = len;
    m->flushes = s->flushes + to->flushes;
    for (unsigned w = 0; w < WHY_COUNT; w++) {
        m->before[w] = reason_count(to, (reason_t)w);
    }
    for (size_t i = 0; i < len; i++) {
        s->data[i] = payload(s, number, i);
    }
    if (isotp_send(&s->tp, s->data, len, clock_ms) != CL_OK) {
        broken("send_refused", s);
        return;
    }
    note(s, "starts a send, bytes", (unsigned long)len);
    s->started++;
    s->acked = 0;
    s->quiet_polls = 0;
    s->running = true;
    total.sends++;
}

static bool nothing_happened(const side_t *to, const message_t *m) {
    bool same = m->len <= to->rx_cap;
    for (unsigned w = 0; w < WHY_COUNT; w++) {
        same = same && m->before[w] == reason_count(to, (reason_t)w);
    }
    return same;
}

static void check_sender(side_t *s) {
    if (!s->running || isotp_tx_state(&s->tp) != ISOTP_TX_IDLE) {
        return;
    }
    s->running = false;
    memset(s->data, 0xEE, sizeof(s->data)); /* the send is over: nobody may read this now */
    message_t *m = &s->msg[s->started - 1U];
    const cl_status_t result = isotp_tx_result(&s->tp);
    m->ok = result == CL_OK;
    note(s, cl_status_str(result), 0);
    total.ok += m->ok ? 1U : 0U;
    total.failed += m->ok ? 0U : 1U;
    if (m->ok && s->acked != frames_needed(m->len)) {
        broken("ok_but_not_acknowledged", s);
    }
    if (result == CL_AGAIN) {
        broken("no_result", s);
    }
    /* The flow control for this node can get lost too. */
    if (!m->ok && plan.clean && reason_count(s, WHY_LOST) == 0U &&
        m->flushes == s->flushes + peer_of(s)->flushes && nothing_happened(peer_of(s), m)) {
        broken("failed_without_a_fault", s);
    }
    if (result == CL_ERR_TIMEOUT && !plan.sloppy) {
        flush(s); /* as bxcan_isotp.h asks */
    }
}

static void check_delivery(side_t *s) {
    const uint8_t *got = NULL;
    size_t len = 0;
    if (isotp_rx_take(&s->tp, &got, &len) != CL_OK) {
        return;
    }
    side_t *from = peer_of(s);
    const unsigned number = got[0];
    note(s, "takes message", number);
    bool good = number < from->started && len == from->msg[number].len;
    for (size_t i = 0; good && i < len; i++) {
        good = got[i] == payload(from, number, i);
    }
    if (!good) {
        broken("bad_data_delivered", s);
        return;
    }
    if ((int)number < s->last || ((int)number == s->last && !from->msg[number].repeated)) {
        broken("delivered_again", s);
    }
    for (size_t i = 0; i < GUARD; i++) {
        if (s->rx_buf[s->rx_cap + i] != GUARD_BYTE) {
            broken("receive_buffer_overrun", s);
        }
    }
    s->last = (int)number;
    total.delivered += from->msg[number].delivered ? 0U : 1U;
    from->msg[number].delivered = true;
    isotp_rx_release(&s->tp);
}

static bool receiver_is_empty(const side_t *s) {
    return s->hw.fifo_n == 0U && atomic_load(&s->can.rx.head) == atomic_load(&s->can.rx.tail) &&
           isotp_rx_state(&s->tp) != ISOTP_RX_READY;
}

/* Once the receiver has worked off everything it holds: is a message missing that was CL_OK? */
static void judge(side_t *from) {
    const side_t *to = peer_of(from);
    if (!receiver_is_empty(to)) {
        return;
    }
    const unsigned finished = from->started - (from->running ? 1U : 0U);
    for (; from->judged < finished; from->judged++) {
        const message_t *m = &from->msg[from->judged];
        if (!m->ok || m->delivered) {
            continue;
        }
        if (nothing_happened(to, m)) {
            broken("ok_but_not_delivered", from);
            return;
        }
        unsigned why = (m->len > to->rx_cap) ? (unsigned)WHY_TOO_LONG : (unsigned)WHY_LOST;
        while (why > (unsigned)WHY_TOO_LONG && why < (unsigned)WHY_COUNT - 1U &&
               m->before[why] == reason_count(to, (reason_t)why)) {
            why++;
        }
        total.missing[why]++;
    }
}

static bool is_go_on(const side_t *s, const bxcan_msg_t *m) {
    return m->id == s->tp.cfg.tx_id && m->data[0] == 0x30U;
}

/* A flow control "go on" that was handed over since `seq` needs a reception it belongs to. */
static void check_go_on(const side_t *s, uint32_t seq) {
    if (isotp_rx_state(&s->tp) == ISOTP_RX_WAIT_CF) {
        return;
    }
    bool found = false;
    for (unsigned m = 0; m < BXCAN_MAILBOXES; m++) {
        const bxcan_slot_t *x = &s->can.slot[m];
        found = found || (x->busy && (int32_t)(x->seq - seq) >= 0 && is_go_on(s, &x->msg));
    }
    for (size_t i = 0; i < s->can.queued; i++) {
        const bxcan_tx_entry_t *x = &s->queue[i];
        found = found || ((int32_t)(x->seq - seq) >= 0 && is_go_on(s, &x->msg));
    }
    if (found) {
        broken("go_on_without_a_reception", s);
    }
}

static void poll_isotp(side_t *s) {
    const uint32_t seq = s->can.next_seq;
    (void)bxcan_isotp_poll(&s->link, clock_ms);
    /* The timeout is counted from poll to poll. One poll sees that a pause has begun, one hands
     * over the next frame, one starts the time, one ends it, and each can be 150 ms late. */
    s->quiet_from = (s->quiet_polls == 0U) ? clock_ms : s->quiet_from;
    s->quiet_polls++;
    if (s->running && isotp_tx_state(&s->tp) != ISOTP_TX_IDLE && s->quiet_polls > 4U &&
        clock_ms - s->quiet_from > 7U * TIMEOUT_MS) {
        broken("send_never_ends", s);
    }
    check_go_on(s, seq);
    const cl_status_t e = isotp_rx_error(&s->tp);
    if (e != CL_OK) {
        note(s, "receive error", (unsigned long)(-(int)e));
    }
    s->why[WHY_GAVE_UP] += (e == CL_ERR_TIMEOUT) ? 1U : 0U;
    uint32_t gaps = reason_count(s, WHY_LOST);
    gaps += s->why[WHY_RESTART] + s->why[WHY_ABSENT] + s->why[WHY_REPEATED];
    if (e == CL_ERR_FORM || (e == CL_ERR_SEQ && gaps == 0U)) {
        broken("receive_error_without_a_reason", s);
    }
}

/* Up to four more and four less urgent identifiers, so that mailboxes get aborted. */
static void send_other_frames(side_t *s) {
    const unsigned n = 1U + below(5);
    for (unsigned i = 0; i < n; i++) {
        can_frame_t f;
        memset(&f, 0, sizeof(f));
        f.id = ((below(2) == 0U) ? 0x100U : 0x7F0U) + 2U * below(4) + number_of(s);
        f.len = 8;
        (void)bxcan_send(&s->can, &f);
    }
}

static void main_loop(side_t *s, bool may_send) {
    if (s->stalled > 0U) {
        s->stalled--;
        return;
    }
    if (chance(plan.stall)) {
        s->stalled = 1U + below(150);
        total.stalls++;
    }
    if (s->can.state == BXCAN_OFF || chance(plan.restart)) {
        restart(s);
    }
    if (chance(plan.start_over)) {
        start_over(s);
    }
    if (chance(plan.flush)) {
        flush(s);
    }
    if (chance(plan.other_frames)) {
        send_other_frames(s);
    }
    if (chance(900)) {
        (void)bxcan_poll(&s->can);
    }
    if (chance(plan.poll)) {
        poll_isotp(s);
    }
    check_sender(s);
    if (chance(plan.take)) {
        check_delivery(s);
    }
    if (may_send && !s->running && s->started < MAX_SENDS && chance(plan.send)) {
        start_send(s, random_length());
    }
}

/* One millisecond: about four frames at 500 kbit/s, and those that on_access moves. */
static void tick(bool may_send) {
    clock_ms++;
    total.wraps += (clock_ms == 0U) ? 1U : 0U;
    for (unsigned i = 0; i < 8U; i++) {
        wire_step();
        serve_both();
    }
    const unsigned first = below(2);
    main_loop(&side[first], may_send);
    main_loop(&side[1U - first], may_send);
    total.both += (side[0].running && side[1].running) ? 1U : 0U;
    unplugged -= (unplugged > 0U) ? 1U : 0U;
    if (unplugged == 0U && chance(plan.unplug)) {
        unplugged = 1U + below(1000);
        total.unplugs++;
    }
    for (unsigned n = 0; n < NODES; n++) {
        side_t *s = &side[n];
        s->irq_stalled -= (s->irq_stalled > 0U) ? 1U : 0U;
        if (s->irq_stalled == 0U && chance(plan.irq_stall)) {
            s->irq_stalled = 1U + below(4);
        }
        bxcan_model_quiet(&s->hw, 1U + below(40));
        judge(s);
    }
}

/* ---- one run ---- */

static unsigned pick(const unsigned *from, unsigned n) {
    return from[below(n)];
}

#define COUNT(...) (sizeof((unsigned[]){__VA_ARGS__}) / sizeof(unsigned))
#define PICK(...) pick((const unsigned[]){__VA_ARGS__}, (unsigned)COUNT(__VA_ARGS__))

static void make_plan(void) {
    memset(&plan, 0, sizeof(plan));
    plan.poll = 1000;
    plan.take = 1000;
    plan.send = PICK(1000, 300, 50);
    plan.clean = below(8) == 0U;
    if (plan.clean) {
        total.clean_runs++;
        return;
    }
    plan.witness = below(4) == 0U;
    plan.sloppy = below(4) == 0U;
    plan.error = PICK(0, 10, 100, 300);
    plan.repeat = PICK(0, 0, 20);
    plan.bus_off = PICK(0, 0, 1, 5);
    plan.flush = PICK(0, 0, 5, 20);
    plan.restart = PICK(0, 0, 2, 10);
    plan.start_over = PICK(0, 0, 0, 5);
    plan.stall = PICK(0, 0, 5, 30);
    plan.irq_stall = PICK(0, 0, 10);
    plan.unplug = PICK(0, 0, 0, 3);
    plan.other_frames = PICK(0, 0, 100, 500);
    plan.poll = PICK(1000, 1000, 500, 200);
    plan.take = PICK(1000, 1000, 300);
}

static void set_up(side_t *s) {
    const unsigned n = number_of(s);
    memset(s, 0, sizeof(*s));
    s->last = -1;
    bxcan_model_init(&s->hw);
    s->cfg.regs = &s->hw.window;
    s->cfg.filter_regs = &s->hw.window;
    (void)bxcan_timing_calc(8000000, 500000, 875, 0, &s->cfg.timing);
    s->cfg.filters = accept_all;
    s->cfg.nfilters = 1;
    s->cfg.rx_buf = s->ring;
    s->cfg.rx_cap = plan.clean ? 64U : (size_t)2U << below(6);
    s->cfg.tx_buf = s->queue;
    s->cfg.tx_cap = 1U + below(16);
    s->cfg.now_ms = fake_now;
    s->cfg.timeout_ms = 10;
    s->cfg.max_spins = 1000;
    s->cfg.auto_recover = true;
    s->cfg.recover_wait_ms = below(30);
    const isotp_cfg_t c = {.tx_id = (n == 0U) ? 0x7E0U : 0x7E8U,
                           .rx_id = (n == 0U) ? 0x7E8U : 0x7E0U,
                           .frame_len = 8,
                           .block_size = (uint8_t)PICK(0, 0, 1, 2, 8, 16, 16, 1U + below(40)),
                           .stmin = (uint8_t)PICK(0, 0, 0, 1, 3, 5),
                           .pad_byte = 0xCC,
                           .timeout_ms = TIMEOUT_MS};
    s->rx_cap = (below(3) == 0U) ? 100U + below(400) : ISOTP_MAX_MESSAGE;
    memset(&s->rx_buf[s->rx_cap], GUARD_BYTE, GUARD);
    if (isotp_init(&s->tp, &c, s->rx_buf, s->rx_cap) != CL_OK ||
        bxcan_isotp_init(&s->link, &s->can, &s->tp, NULL, NULL) != CL_OK ||
        bxcan_init(&s->can, &s->cfg) != CL_OK) {
        broken("set_up_failed", s);
    }
}

static bool at_rest(const side_t *s) {
    /* After bxcan_init the driver may not know yet that the controller is still bus-off. */
    const bool on_bus = s->can.state == BXCAN_RUNNING && bxcan_model_on_bus(&s->hw);
    return on_bus && !s->running && isotp_rx_state(&s->tp) == ISOTP_RX_IDLE &&
           receiver_is_empty(s) && bxcan_tx_idle(&s->can) && !s->link.has_waiting;
}

/* The faults are over. Everything that was started has to end. */
static bool settles(void) {
    for (unsigned t = 0; t < CALM_MS && !run_broken; t++) {
        if (at_rest(&side[0]) && at_rest(&side[1])) {
            return true;
        }
        tick(false);
    }
    return false;
}

static void one_run(void) {
    rng = seed * 2654435761U;
    rng = (rng == 0U) ? 1U : rng;
    run_broken = false;
    traced = 0;
    in_irq = false;
    unplugged = 0;
    wire_owner = -1;
    bxcan_model_reset_all();
    make_plan();
    clock_ms = (below(3) == 0U) ? 0U - below(CHAOS_MS) : rnd();
    set_up(&side[0]);
    set_up(&side[1]);
    bxcan_model_set_hook(on_access, NULL);
    for (unsigned t = 0; t < CHAOS_MS && !run_broken; t++) {
        tick(true);
    }
    const bool was_clean = plan.clean;
    memset(&plan, 0, sizeof(plan));
    plan.poll = 1000;
    plan.take = 1000;
    plan.clean = was_clean;
    unplugged = 0;
    for (unsigned n = 0; n < NODES; n++) {
        side[n].stalled = 0;
        side[n].irq_stalled = 0;
        side[n].tp.cfg.block_size = 1; /* so that the smallest ring is large enough */
    }
    if (!settles()) {
        broken("hang", at_rest(&side[0]) ? &side[1] : &side[0]);
    }
    for (unsigned n = 0; n < NODES && !run_broken; n++) {
        side_t *s = &side[n];
        start_send(s, 100);
        if (!settles() || !s->msg[s->started - 1U].ok || !s->msg[s->started - 1U].delivered) {
            broken("dead_afterwards", s);
        }
    }
    for (unsigned n = 0; n < NODES && !run_broken; n++) {
        judge(&side[n]);
        if (side[n].judged != side[n].started) {
            broken("message_not_judged", &side[n]);
        }
        if (side[n].hw.violations != 0U) {
            broken("forbidden_register_write", &side[n]);
        }
    }
    total.runs++;
}

static void report(void) {
    (void)printf("isotp-adversary: %lu runs (%lu without faults), %lu broken\n", total.runs,
                 total.clean_runs, total.broken);
    (void)printf("  %lu sends: %lu CL_OK, %lu failed. %lu messages delivered\n", total.sends,
                 total.ok, total.failed, total.delivered);
    (void)printf("  faults: %lu frame errors, %lu bus-offs, %lu flushes, %lu driver restarts\n",
                 total.errors, total.bus_offs, total.flushes, total.restarts);
    (void)printf("          %lu ISO-TP restarts, %lu cable pulls, %lu stalls\n", total.start_overs,
                 total.unplugs, total.stalls);
    (void)printf("  %lu clock wraps, %lu ms with both sides sending\n", total.wraps, total.both);
    (void)printf("  %lu pauses between consecutive frames measured\n", total.pauses);
    (void)printf("  CL_OK, all frames acknowledged, but the program did not get the message:\n");
    for (unsigned w = 0; w < WHY_COUNT; w++) {
        (void)printf("    %6lu  %s\n", total.missing[w], why_text[w]);
    }
    for (unsigned i = 0; i < MAX_RULES && rules[i] != NULL; i++) {
        (void)printf("  broken: %s in %lu runs\n", rules[i], times[i]);
    }
}

/* A run that never meets a fault proves nothing. */
static bool everything_happened(void) {
    bool all = total.clean_runs > 0U && total.ok > 0U && total.failed > 0U;
    all = all && total.wraps > 0U && total.both > 0U && total.errors > 0U && total.bus_offs > 0U;
    all = all && total.flushes > 0U && total.restarts > 0U && total.unplugs > 0U;
    all = all && total.stalls > 0U && total.start_overs > 0U && total.pauses > 0U;
    for (unsigned w = 0; w < WHY_COUNT; w++) {
        all = all && total.missing[w] > 0U;
    }
    return all;
}

int main(int argc, char **argv) {
    const bool stop = argc == 4 && strcmp(argv[3], "stop") == 0;
    if (argc != 3 && !stop) {
        (void)fprintf(stderr, "usage: isotp_adversary <first seed> <number of seeds> [stop]\n");
        return 2;
    }
    const uint32_t first = (uint32_t)strtoul(argv[1], NULL, 10);
    const uint32_t count = (uint32_t)strtoul(argv[2], NULL, 10);
    for (uint32_t i = 0; i < count && !(stop && total.broken > 0U); i++) {
        seed = first + i;
        one_run();
    }
    report();
    if (!stop && count >= 1000U && total.broken == 0U && !everything_happened()) {
        (void)printf("FAIL some_fault_never_happened\n");
        return 1;
    }
    return (total.broken == 0U) ? 0 : 1;
}
