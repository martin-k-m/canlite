/* A CAN bus simulator: several nodes share one wire. It plays one frame at a
 * time, bit by bit, the way the real wire works:
 *   - the bus level is the AND of every transmitter's bit (0 = dominant wins),
 *   - a node that sends 1 but reads 0 inside the arbitration field has lost,
 *   - a receiver that decodes the frame correctly pulls the ACK slot dominant,
 *   - errors raise the transmit and receive error counters (TEC and REC), which
 *     move a node between error-active, error-passive and bus-off,
 *   - a bus-off node comes back only after 128 groups of 11 recessive bits.
 * Time is counted in nanoseconds at one fixed bit rate.
 * Not modelled: bit timing and sample points, the data-phase speed-up of FD,
 * error frames on the wire, suspend-transmission time. See docs/LIMITS.md.
 */
#ifndef CANLITE_CAN_BUS_H
#define CANLITE_CAN_BUS_H

#include <stdbool.h>
#include <stdint.h>

#include "canlite/can.h"

#define CAN_BUS_MAX_NODES 8U
#define CAN_NODE_TXQ 8U
#define CAN_NODE_RXQ 16U

/* Error-frame class bits. The values are the same as the Linux SocketCAN
 * error classes (linux/can/error.h), so logs look like real candump logs. */
#define CANB_ERR_FLAG 0x20000000U /* set in the id of an error frame */
#define CANB_ERR_LOSTARB 0x002U
#define CANB_ERR_PROT 0x008U
#define CANB_ERR_ACK 0x020U
#define CANB_ERR_BUSOFF 0x040U
#define CANB_ERR_BUSERROR 0x080U

typedef enum { CAN_NODE_ACTIVE = 0, CAN_NODE_PASSIVE = 1, CAN_NODE_BUS_OFF = 2 } can_node_state_t;

typedef enum { CAN_EV_FRAME = 0, CAN_EV_ERROR = 1, CAN_EV_STATE = 2 } can_event_kind_t;

typedef struct {
    can_event_kind_t kind;
    uint64_t t_ns;          /* bus time at the end of the event */
    int node;               /* sender for CAN_EV_FRAME, affected node otherwise */
    can_frame_t frame;      /* CAN_EV_FRAME only */
    uint32_t err_class;     /* CAN_EV_ERROR only: CANB_ERR_* bits */
    can_node_state_t state; /* CAN_EV_STATE only: the new state */
} can_event_t;

typedef void (*can_event_fn)(void *ctx, const can_event_t *ev);

typedef struct {
    bool attached;
    bool listen_only;    /* receives, never acknowledges, never sends */
    bool tx_by_priority; /* send queue order: false = first in first out, true = by id */
    can_node_state_t state;
    bool recovering;         /* bus-off and counting towards recovery */
    uint16_t recovery_count; /* groups of 11 recessive bits seen so far, of 128 */
    uint64_t recovery_ns;    /* idle time seen since the last full group */
    uint16_t tec;
    uint16_t rec;
    can_frame_t txq[CAN_NODE_TXQ];
    uint8_t tx_head;
    uint8_t tx_count;
    can_frame_t rxq[CAN_NODE_RXQ];
    uint8_t rx_head;
    uint8_t rx_count;
    uint32_t tx_ok;
    uint32_t rx_ok;
    uint32_t arb_lost;
    uint32_t tx_errors;
    uint32_t rx_dropped; /* receive queue was full */
} can_node_t;

typedef struct {
    can_node_t node[CAN_BUS_MAX_NODES];
    uint32_t bit_ns;
    uint64_t now_ns;
    size_t flip_bit;
    uint32_t flip_count;
    can_event_fn on_event;
    void *event_ctx;
} can_bus_t;

/* bitrate in bits per second, 1000 to 8000000. */
cl_status_t can_bus_init(can_bus_t *bus, uint32_t bitrate);
void can_bus_set_event_sink(can_bus_t *bus, can_event_fn fn, void *ctx);
/* Returns the node number (0..7) or a negative status. */
int can_bus_add_node(can_bus_t *bus, bool listen_only);

/* Queue a frame for sending. CL_ERR_BUSY if the queue is full, CL_ERR_BUS_OFF if
 * the node is bus-off. */
cl_status_t can_bus_send(can_bus_t *bus, int node, const can_frame_t *f);
/* Take the oldest received frame. CL_AGAIN if there is none. */
cl_status_t can_bus_recv(can_bus_t *bus, int node, can_frame_t *out);

/* Choose the order of a node's send queue. false (the default) is first in, first
 * out. true keeps the frame that would win arbitration at the front, and frames
 * with the same id in the order they were sent. CL_ERR_STATE if frames are queued. */
cl_status_t can_bus_set_tx_priority(can_bus_t *bus, int node, bool by_priority);

/* Let an idle bus wait until time t_ns. CL_ERR_STATE if a node that may send still has
 * a frame queued, CL_ERR_RANGE if t_ns is in the past. CL_AGAIN if a node with queued
 * frames finished bus-off recovery before t_ns: time stops there, so it can send. */
cl_status_t can_bus_idle_until(can_bus_t *bus, uint64_t t_ns);

/* Play one frame slot (one attempt, success or not). false if nobody had
 * anything to send. */
bool can_bus_step(can_bus_t *bus);
/* Step until idle or max_steps. Returns the number of steps taken. */
uint32_t can_bus_run(can_bus_t *bus, uint32_t max_steps);

/* Fault injection: flip wire bit number bit_index in the next `count` frames. */
void can_bus_inject_bit_flip(can_bus_t *bus, size_t bit_index, uint32_t count);
/* Ask a bus-off node to recover. It stays bus-off until it has seen 11 recessive bits
 * in a row 128 times (CAN 2.0 Part A, fault confinement rule 12). Every frame slot on
 * the bus, good or damaged, gives one such group at its end (delimiter, end of frame
 * and intermission). Idle time gives one group per 11 bits. Time only passes through
 * can_bus_step() and can_bus_idle_until(). CL_ERR_STATE if the node is not bus-off,
 * CL_ERR_BUSY if it was already asked. */
cl_status_t can_bus_request_recovery(can_bus_t *bus, int node);

/* Shortcut for a quiet bus: request recovery and let idle time pass until the node is
 * back (128 * 11 bit times if nothing was counted before). CL_ERR_STATE if the node is
 * not bus-off or another node has a frame queued: use can_bus_request_recovery() then.
 * CL_AGAIN if another recovering node with queued frames came back first. */
cl_status_t can_bus_recover(can_bus_t *bus, int node);

/* Format an event as one candump -L style line (no newline), e.g.
 *   (12.000345) can0 123#DEADBEEF
 * Error frames print as 2000xxxx#... ids, state changes as "# comment" lines.
 * Returns the length written, or 0 if buf is too small. */
size_t can_event_format(const can_event_t *ev, const char *ifname, char *buf, size_t cap);

#endif
