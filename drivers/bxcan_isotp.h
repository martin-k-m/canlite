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
    uint32_t drops;    /* can->tx_drops when the send began */
    bool timing;       /* a frame waits to get out, and none has left since moved_ms */
    uint32_t tx_ok;    /* frames this node had sent at moved_ms */
    uint32_t moved_ms; /* when that began */
} bxcan_isotp_t;

cl_status_t bxcan_isotp_init(bxcan_isotp_t *l, bxcan_t *can, isotp_t *tp, bxcan_other_fn on_other,
                             void *ctx);

/* Move what can be moved, then return. Call it often: every millisecond or after WFI.
 * CL_OK, or CL_ERR_BUS_OFF if the node is off the bus now. A message being received ends by
 * timeout, also when its flow control cannot get out.
 *
 * How a send ends. isotp_send() returning CL_OK only means "started". The send is over when
 * isotp_tx_state() is IDLE, and then isotp_tx_result() is:
 *   CL_OK           every frame was acknowledged by at least one node on the bus. That is not
 *                   yet the answer of the receiving program: ISO-TP has no such answer.
 *   CL_ERR_BUS_OFF  bus-off, also if it began and ended between two calls
 *   CL_ERR_NO_ACK   bxcan_tx_flush threw frames away (of any id), or bxcan_init was called
 *   CL_ERR_TIMEOUT  no flow control, or frames were waiting and this node sent none for
 *                   timeout_ms. They are still queued: call bxcan_tx_flush before you go on.
 *   others          see isotp_tx_result
 * bxcan_tx_flush also throws away a flow control for the other node, so its send can time out.
 * An error means "not known to have arrived". The message may still be complete at the other end.
 * Nothing else in the program may send with the tx_id of this endpoint.
 *
 * How a reception ends. If the driver may have missed a frame (FIFO or ring full, bus-off,
 * bxcan_init), a message being received ends with CL_ERR_SEQ when the next frame comes, also if
 * the lost frame was not part of it. ISO-TP alone cannot be sure to notice: its sequence number
 * has 4 bits and it has no checksum.
 *
 * STmin: src/isotp.c counts the pause from the moment it hands out a frame. The frame may then
 * wait for the bus, so this layer counts again, from the moment the frame has been sent. It
 * adds one tick, because a pause of n ticks can be almost one tick shorter than n ms. */
cl_status_t bxcan_isotp_poll(bxcan_isotp_t *l, uint32_t now_ms);

#endif
