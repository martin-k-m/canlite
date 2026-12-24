#include "bxcan_isotp.h"

#include <string.h>

/* Limits per call, so that a busy bus cannot keep the main loop in here. */
#define MAX_RX_PER_POLL 32U
#define MAX_TX_PER_POLL 8U

cl_status_t bxcan_isotp_init(bxcan_isotp_t *l, bxcan_t *can, isotp_t *tp, bxcan_other_fn on_other,
                             void *ctx) {
    if (l == NULL || can == NULL || tp == NULL) {
        return CL_ERR_ARG;
    }
    if (tp->cfg.frame_len != CAN_MAX_DATA_CLASSIC) {
        return CL_ERR_RANGE; /* bxCAN has no CAN-FD */
    }
    memset(l, 0, sizeof(*l));
    l->can = can;
    l->tp = tp;
    l->on_other = on_other;
    l->ctx = ctx;
    return CL_OK;
}

static bool in_driver(const bxcan_isotp_t *l) {
    const uint8_t flags = l->tp->cfg.extended_ids ? CAN_FLAG_EXT : 0U;
    return bxcan_tx_has(l->can, l->tp->cfg.tx_id, flags);
}

/* The waiting frame belongs to the message being sent. A flow control answers the other
 * direction. */
static bool message_waits(const bxcan_isotp_t *l) {
    return l->has_waiting && (l->waiting.data[0] >> 4U) != 3U;
}

/* The driver may have missed a frame since we last looked. The rest of the message being received
 * could then be part of another message. */
static void check_gaps(bxcan_isotp_t *l) {
    const uint32_t gaps = bxcan_rx_gaps(l->can);
    if (gaps != l->gaps || l->can->started != l->started) {
        l->gaps = gaps;
        l->started = l->can->started;
        isotp_rx_fail(l->tp, CL_ERR_SEQ);
    }
}

/* A "go on" is waiting, but its reception has ended. */
static bool stale_go_on(const bxcan_isotp_t *l) {
    return l->has_waiting && l->waiting.data[0] == 0x30U &&
           isotp_rx_state(l->tp) != ISOTP_RX_WAIT_CF;
}

/* Notice when the last consecutive frame has left. Reads the clock after looking, so the pause
 * can only come out too long. */
static void track_gap(bxcan_isotp_t *l) {
    if (l->cf_out && !in_driver(l)) {
        l->cf_out = false;
        l->gap_runs = true;
        l->gap_from = l->can->cfg.now_ms(l->can->cfg.ctx);
    }
}

static bool must_pause(bxcan_isotp_t *l) {
    const isotp_t *tp = l->tp;
    if (isotp_tx_state(tp) != ISOTP_TX_SEND_CF || tp->tx_stmin_ms == 0U || tp->fc_pending) {
        return false; /* no pause asked for, or a flow control has to go out first */
    }
    if (l->cf_out) {
        return true;
    }
    if (l->gap_runs) {
        const uint32_t passed = l->can->cfg.now_ms(l->can->cfg.ctx) - l->gap_from;
        l->gap_runs = passed <= tp->tx_stmin_ms;
    }
    return l->gap_runs;
}

/* A frame of the message being sent is lost. Do not go on, and do not report success. */
static void fail_send(bxcan_isotp_t *l, cl_status_t why) {
    isotp_tx_fail(l->tp, why);
    l->has_waiting = l->has_waiting && !message_waits(l);
    l->cf_out = false;
    l->gap_runs = false;
    l->timing = false;
}

static bool is_bus_off(const bxcan_t *can) {
    return can->state != BXCAN_OFF && (can->state != BXCAN_RUNNING || bxcan_errors(can).bus_off);
}

/* The only place where a send succeeds. A frame leaves the driver in two ways: acknowledged, or
 * thrown away. The transmit interrupt may take frames out at any moment, but it throws away only
 * what drop_all marked, and drop_all runs in the main loop, like this code, and counts first.
 * check_send has just ended every send with a drop, and none can come before this runs. So
 * "nothing left" means that all were acknowledged. */
static void finish_if_sent(bxcan_isotp_t *l) {
    if (isotp_tx_state(l->tp) == ISOTP_TX_WAIT_SENT && !message_waits(l) && !in_driver(l)) {
        isotp_tx_sent(l->tp);
    }
}

/* End a send that cannot succeed any more. Also give up on a frame that does not get out: while
 * one waits, isotp_poll is not called and its own timeouts do not run. */
static void check_send(bxcan_isotp_t *l, uint32_t now_ms) {
    const uint32_t tx_ok = bxcan_get_stats(l->can).tx_ok;
    const isotp_tx_state_t state = isotp_tx_state(l->tp);
    const bool dropped = l->drops != l->can->tx_drops;
    if (state == ISOTP_TX_IDLE || state == ISOTP_TX_SEND_FIRST) {
        /* Nothing of a new message was handed out yet, so it starts with a clean sheet. */
        l->has_waiting = l->has_waiting && !message_waits(l);
        l->drops = l->can->tx_drops;
        l->timing = l->timing && !dropped;
    } else if (dropped) {
        fail_send(l, l->can->drop_why);
        return;
    }
    const bool blocked = l->has_waiting || (state != ISOTP_TX_IDLE && in_driver(l));
    if (!blocked) {
        l->timing = false;
    } else if (!l->timing || tx_ok != l->tx_ok) {
        l->timing = true;
        l->tx_ok = tx_ok;
        l->moved_ms = now_ms;
    } else if (now_ms - l->moved_ms > l->tp->cfg.timeout_ms) {
        l->has_waiting = false; /* a flow control this old is of no use either */
        l->timing = false;
        if (state != ISOTP_TX_IDLE) {
            fail_send(l, CL_ERR_TIMEOUT);
        }
    }
}

cl_status_t bxcan_isotp_poll(bxcan_isotp_t *l, uint32_t now_ms) {
    can_frame_t f;
    for (unsigned i = 0; i < MAX_RX_PER_POLL && bxcan_recv(l->can, &f) == CL_OK; i++) {
        check_gaps(l); /* after taking the frame and before using it */
        if (isotp_on_frame(l->tp, &f, now_ms) == CL_AGAIN && l->on_other != NULL) {
            l->on_other(l->ctx, &f);
        }
    }
    check_gaps(l);
    l->tp->tx_confirm = true; /* here and not in init, because isotp_init clears it */
    check_send(l, now_ms);
    l->has_waiting = l->has_waiting && !stale_go_on(l);
    for (unsigned i = 0; i < MAX_TX_PER_POLL; i++) {
        /* isotp_poll hands out each frame once. If the driver is full, keep the frame. */
        track_gap(l);
        finish_if_sent(l);
        if (!l->has_waiting) {
            if (must_pause(l)) {
                break;
            }
            if (isotp_poll(l->tp, now_ms, &l->waiting) != CL_OK) {
                break;
            }
            l->has_waiting = true;
        }
        const cl_status_t st = bxcan_send(l->can, &l->waiting);
        if (st == CL_ERR_BUSY) {
            break;
        }
        const bool ours = message_waits(l); /* a lost flow control is not our send */
        l->has_waiting = false;
        if (st != CL_OK) {
            if (ours) {
                fail_send(l, st);
            }
            return st;
        }
        l->cf_out = l->cf_out || (l->waiting.data[0] >> 4U) == 2U;
    }
    /* The send may have ended in isotp_poll. The next one gets its own time. */
    l->timing = l->timing && (l->has_waiting || isotp_tx_state(l->tp) != ISOTP_TX_IDLE);
    return is_bus_off(l->can) ? CL_ERR_BUS_OFF : CL_OK;
}
