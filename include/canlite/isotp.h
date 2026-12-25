/* ISO-TP-lite: ISO 15765-2 style transport on top of CAN frames. A message of up
 * to 4095 bytes is cut into frames and put back together.
 *
 *   single frame (SF)       whole message fits in one frame
 *   first frame (FF)        starts a long message, carries its total length
 *   flow control (FC)       receiver answers FF: CTS (go), WAIT, or OVERFLOW,
 *                           with a block size and a minimum gap (STmin)
 *   consecutive frame (CF)  the rest of the message, numbered 1..15, 0, 1 ...
 *
 * "Lite" means: normal addressing only (one CAN id each way), no extended
 * addressing, no 32-bit lengths, STmin in microseconds is rounded up to 1 ms,
 * and one message in each direction at a time.
 *
 * No heap and no callbacks. The endpoint is a state machine you drive:
 *   isotp_on_frame()  - feed it every CAN frame you receive
 *   isotp_poll()      - ask it for the next frame to send, call it often
 * The receive buffer is yours. The data you pass to isotp_send() must stay
 * unchanged until the send finishes.
 */
#ifndef CANLITE_ISOTP_H
#define CANLITE_ISOTP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "canlite/can.h"

#define ISOTP_MAX_MESSAGE 4095U

typedef struct {
    uint32_t tx_id;      /* CAN id of the frames this endpoint sends */
    uint32_t rx_id;      /* CAN id of the frames this endpoint accepts */
    bool extended_ids;   /* both ids are 29 bit */
    uint8_t frame_len;   /* 8 for classic CAN, or 12, 16, 20, 24, 32, 48, 64 for FD */
    uint8_t block_size;  /* BS we tell the sender to use, 0 = send everything */
    uint8_t stmin;       /* STmin byte we tell the sender to use: 0..0x7F ms */
    uint8_t pad_byte;    /* fills unused bytes, often 0xCC or 0xAA */
    uint32_t timeout_ms; /* N_Bs and N_Cr: how long to wait for FC or CF. 0 = 1000 */
    uint8_t max_wait;    /* how many FC.WAIT frames we accept in a row. 0 = 10 */
} isotp_cfg_t;

typedef enum {
    ISOTP_TX_IDLE = 0,   /* nothing in progress (see isotp_tx_result for the last outcome) */
    ISOTP_TX_SEND_FIRST, /* the SF or FF is ready to go out */
    ISOTP_TX_WAIT_FC,    /* waiting for the receiver's flow control */
    ISOTP_TX_SEND_CF,    /* sending consecutive frames, honouring STmin and block size */
    ISOTP_TX_WAIT_SENT   /* tx_confirm only: all frames handed out, waiting for isotp_tx_sent */
} isotp_tx_state_t;

typedef enum {
    ISOTP_RX_IDLE = 0,
    ISOTP_RX_WAIT_CF, /* got an FF, collecting CFs */
    ISOTP_RX_READY    /* a complete message waits for isotp_rx_take */
} isotp_rx_state_t;

typedef struct {
    isotp_cfg_t cfg;
    uint8_t *rx_buf;
    size_t rx_cap;

    isotp_tx_state_t tx_state;
    cl_status_t tx_result;
    const uint8_t *tx_data;
    size_t tx_len;
    size_t tx_pos;
    uint8_t tx_sn;
    uint8_t tx_bs;
    uint8_t tx_block_left;
    uint32_t tx_stmin_ms;
    uint32_t tx_next_ms;
    uint32_t tx_deadline_ms;
    uint8_t tx_waits;
    bool tx_confirm; /* set by a layer below that calls isotp_tx_sent. isotp_init clears it */

    isotp_rx_state_t rx_state;
    cl_status_t rx_error;
    size_t rx_len;
    size_t rx_pos;
    uint8_t rx_sn;
    uint8_t rx_dl;
    uint8_t rx_block_count;
    uint32_t rx_deadline_ms;
    bool fc_pending;
    uint8_t fc_status; /* 0 CTS, 1 WAIT, 2 OVERFLOW */

    uint32_t rx_dropped; /* messages dropped because the buffer was busy */
    uint32_t rx_ignored; /* frames that made no sense in the current state */
} isotp_t;

/* rx_buf must hold the biggest message you want to accept. */
cl_status_t isotp_init(isotp_t *it, const isotp_cfg_t *cfg, uint8_t *rx_buf, size_t rx_cap);

/* Start sending. CL_ERR_BUSY if a send is running, CL_ERR_RANGE if len is 0 or
 * over 4095. Progress and outcome: isotp_tx_state / isotp_tx_result. */
cl_status_t isotp_send(isotp_t *it, const uint8_t *data, size_t len, uint32_t now_ms);

/* Feed one received CAN frame. CL_OK if it was for us (even if ignored), CL_AGAIN
 * if it carries another id. A frame with len over 64 is ignored. */
cl_status_t isotp_on_frame(isotp_t *it, const can_frame_t *f, uint32_t now_ms);

/* Get the next frame to send. CL_OK: *out is filled, send it. CL_AGAIN: nothing
 * yet. Also runs the timeouts, so call it regularly. */
cl_status_t isotp_poll(isotp_t *it, uint32_t now_ms, can_frame_t *out);

/* For the layer below: will the next isotp_poll at this time hand out a flow control? First ends a
 * reception whose time is up and throws away a "go on" that nobody needs any more, as isotp_poll
 * does. */
bool isotp_fc_due(isotp_t *it, uint32_t now_ms);

isotp_tx_state_t isotp_tx_state(const isotp_t *it);
/* Outcome of the last send: CL_AGAIN while it runs, then CL_OK, CL_ERR_TIMEOUT,
 * CL_ERR_OVERFLOW, CL_ERR_BUSY (too many WAITs), CL_ERR_FORM, or what isotp_tx_fail was given.
 * CL_OK means that the last frame was handed out by isotp_poll. With tx_confirm it means that
 * the layer below reported all frames as sent. */
cl_status_t isotp_tx_result(const isotp_t *it);

/* For the layer below, with tx_confirm: every frame handed out has been sent. Ends a send in
 * state WAIT_SENT with CL_OK, does nothing in any other state. */
void isotp_tx_sent(isotp_t *it);

/* The layer below could not send a frame of this message. Ends the send with result `why`,
 * also if the last frame was already handed out. */
void isotp_tx_fail(isotp_t *it, cl_status_t why);

/* The layer below lost received frames. Ends a reception in progress with error `why`. A finished
 * message stays. */
void isotp_rx_fail(isotp_t *it, cl_status_t why);

/* A finished message. CL_OK fills *data and *len (a view into rx_buf, valid until
 * isotp_rx_release). CL_AGAIN if none. */
cl_status_t isotp_rx_take(const isotp_t *it, const uint8_t **data, size_t *len);
void isotp_rx_release(isotp_t *it);
/* The last receive error (timeout, wrong sequence number, ...), then cleared. */
cl_status_t isotp_rx_error(isotp_t *it);
isotp_rx_state_t isotp_rx_state(const isotp_t *it);

#endif
