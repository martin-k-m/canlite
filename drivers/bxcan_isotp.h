/* ISO-TP (canlite/isotp.h) on top of the bxCAN driver. Main loop only. */
#ifndef CANLITE_BXCAN_ISOTP_H
#define CANLITE_BXCAN_ISOTP_H

#include "bxcan.h"
#include "canlite/isotp.h"

/* A received frame that is not for the ISO-TP endpoint. */
typedef void (*bxcan_other_fn)(void *ctx, const can_frame_t *f);

typedef struct {
    bxcan_t *can;
    isotp_t *tp;
    bxcan_other_fn on_other; /* may be NULL: such frames are dropped */
    void *ctx;
    can_frame_t waiting; /* taken from isotp_poll, but the driver had no room yet */
    bool has_waiting;
    bool cf_out;   /* a consecutive frame was handed over and may not be sent yet */
    bool gap_runs; /* it was sent at gap_from; the receiver asked for a pause (STmin) */
    uint32_t gap_from;
} bxcan_isotp_t;

cl_status_t bxcan_isotp_init(bxcan_isotp_t *l, bxcan_t *can, isotp_t *tp, bxcan_other_fn on_other,
                             void *ctx);

/* Move what can be moved, then return. Call it often: every millisecond or after WFI.
 * CL_OK, or CL_ERR_BUS_OFF. A send that is running when the node is bus-off ends at once with
 * isotp_tx_result() == CL_ERR_BUS_OFF. A message being received ends by timeout. Call it in the
 * same loop as bxcan_poll: a bus-off that begins and ends between two calls is not seen.
 *
 * STmin: src/isotp.c counts the pause from the moment it hands out a frame. The frame may then
 * wait for the bus, so this layer counts again, from the moment the frame has been sent. It
 * adds one tick, because a pause of n ticks can be almost one tick shorter than n ms.
 *
 * isotp_tx_result() == CL_OK means that the last frame was queued, not that it was
 * acknowledged. For a single frame that is all ISO-TP knows. bxcan_tx_idle() knows more. */
cl_status_t bxcan_isotp_poll(bxcan_isotp_t *l, uint32_t now_ms);

#endif
