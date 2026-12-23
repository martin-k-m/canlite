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

cl_status_t bxcan_isotp_poll(bxcan_isotp_t *l, uint32_t now_ms) {
    can_frame_t f;
    for (unsigned i = 0; i < MAX_RX_PER_POLL && bxcan_recv(l->can, &f) == CL_OK; i++) {
        if (isotp_on_frame(l->tp, &f, now_ms) == CL_AGAIN && l->on_other != NULL) {
            l->on_other(l->ctx, &f);
        }
    }
    for (unsigned i = 0; i < MAX_TX_PER_POLL; i++) {
        /* isotp_poll hands out each frame once. If the driver is full, keep the frame. */
        if (!l->has_waiting) {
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
            return st;
        }
    }
    return CL_OK;
}
