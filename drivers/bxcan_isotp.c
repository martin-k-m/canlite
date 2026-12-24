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

/* Notice when the last consecutive frame has left. Reads the clock after looking, so the pause
 * can only come out too long. */
static void track_gap(bxcan_isotp_t *l) {
    const uint8_t flags = l->tp->cfg.extended_ids ? CAN_FLAG_EXT : 0U;
    if (l->cf_out && !bxcan_tx_has(l->can, l->tp->cfg.tx_id, flags)) {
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
    l->has_waiting = false;
    l->cf_out = false;
    l->gap_runs = false;
}

static bool is_bus_off(const bxcan_t *can) {
    return can->state != BXCAN_OFF && (can->state != BXCAN_RUNNING || bxcan_errors(can).bus_off);
}

cl_status_t bxcan_isotp_poll(bxcan_isotp_t *l, uint32_t now_ms) {
    can_frame_t f;
    for (unsigned i = 0; i < MAX_RX_PER_POLL && bxcan_recv(l->can, &f) == CL_OK; i++) {
        if (isotp_on_frame(l->tp, &f, now_ms) == CL_AGAIN && l->on_other != NULL) {
            l->on_other(l->ctx, &f);
        }
    }
    /* Bus-off throws away the queued frames, so a send that is still running has a hole. */
    if (isotp_tx_state(l->tp) != ISOTP_TX_IDLE && is_bus_off(l->can)) {
        fail_send(l, CL_ERR_BUS_OFF);
        return CL_ERR_BUS_OFF;
    }
    for (unsigned i = 0; i < MAX_TX_PER_POLL; i++) {
        /* isotp_poll hands out each frame once. If the driver is full, keep the frame. */
        track_gap(l);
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
        l->has_waiting = false;
        if (st != CL_OK) {
            if ((l->waiting.data[0] >> 4U) != 3U) { /* a lost flow control is not our send */
                fail_send(l, st);
            }
            return st;
        }
        l->cf_out = l->cf_out || (l->waiting.data[0] >> 4U) == 2U;
    }
    return CL_OK;
}
