/* Driver for the bxCAN controller of STM32F4 chips. Classic CAN, FIFO 0 only.
 *
 * Built with Claude Code. It has run against a fake controller on a computer and in
 * the Renode emulator. It has never run on a board or on a real CAN bus.
 *
 * No heap: the queues are arrays you pass in. Every wait has a limit. Who calls what:
 *   main loop     bxcan_init, bxcan_send, bxcan_recv, bxcan_poll, the rest
 *   interrupts    bxcan_irq_tx, bxcan_irq_rx0, bxcan_irq_sce
 * Give the three interrupts the SAME priority, so that they never interrupt each other.
 *
 * Before bxcan_init the board code must switch on the peripheral clock, set up the pins and
 * have now_ms running. docs/BXCAN.md explains the design in plain words.
 */
#ifndef CANLITE_BXCAN_H
#define CANLITE_BXCAN_H

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "bxcan_regs.h"
#include "bxcan_ring.h"
#include "canlite/can.h"
#include "canlite/status.h"

/* ---- bit timing ---- */

/* The controller cuts a bit into time quanta: 1 + ts1 + ts2. It samples after 1 + ts1. */
typedef struct {
    uint16_t prescaler; /* 1..1024 */
    uint8_t ts1;        /* 1..16 quanta */
    uint8_t ts2;        /* 1..8 quanta; the calculator uses 2 or more */
    uint8_t sjw;        /* 1..4 quanta */
    uint32_t bitrate;   /* what the settings really give, rounded */
    uint32_t error_ppm; /* distance from the requested rate, rounded up */
    uint16_t sample_permille;
} bxcan_timing_t;

#define BXCAN_MIN_QUANTA 8U
#define BXCAN_MAX_QUANTA 25U
#define BXCAN_SAMPLE_TOLERANCE 50U /* permille: the sample point may miss by 5 points */

/* Find settings for a rate. pclk_hz is the APB1 clock. Picks the smallest rate error, then
 * the closest sample point, then the most quanta. CL_ERR_RANGE if the rate cannot be hit
 * within max_error_ppm and the sample point within BXCAN_SAMPLE_TOLERANCE. */
cl_status_t bxcan_timing_calc(uint32_t pclk_hz, uint32_t bitrate, uint16_t sample_permille,
                              uint32_t max_error_ppm, bxcan_timing_t *out);

/* ---- acceptance filters ---- */

typedef enum {
    BXCAN_FILTER_ALL = 0, /* everything */
    BXCAN_FILTER_MASK,    /* frames where (id & mask) == (id_a & mask) */
    BXCAN_FILTER_PAIR     /* exactly id_a or id_b */
} bxcan_filter_kind_t;

/* One filter takes one 32-bit filter bank. For MASK and PAIR the frame must also have the
 * same kind as `flags` says: CAN_FLAG_EXT for 29-bit ids, CAN_FLAG_RTR for remote frames. */
typedef struct {
    bxcan_filter_kind_t kind;
    uint8_t flags;
    uint32_t id_a;
    uint32_t mask_or_id_b;
} bxcan_filter_t;

/* ---- the driver ---- */

typedef struct {
    bxcan_msg_t msg;
    uint32_t key; /* arbitration field as a number: the smaller one wins the bus */
    uint32_t seq; /* order of bxcan_send calls, for frames with the same key */
} bxcan_tx_entry_t;

#define BXCAN_TXQ_MAX 32U /* the queue is searched with interrupts off, so keep it short */

typedef struct {
    bxcan_regs_t *regs;
    bxcan_regs_t *filter_regs; /* CAN1 for both controllers: CAN2 has no filters of its own */
    uint8_t first_bank;        /* 0 for CAN1, 14 for CAN2 (the split after reset) */
    bxcan_timing_t timing;
    const bxcan_filter_t *filters; /* at least one: with no filter nothing is received */
    size_t nfilters;               /* up to 14 */
    bxcan_msg_t *rx_buf;
    size_t rx_cap; /* a power of two */
    bxcan_tx_entry_t *tx_buf;
    size_t tx_cap; /* 1..BXCAN_TXQ_MAX, counts frames in mailboxes too */
    uint32_t (*now_ms)(void *ctx);
    void *ctx;
    uint32_t timeout_ms;      /* for entering and leaving init mode, at least 2 */
    uint32_t max_spins;       /* second limit on those waits, in case now_ms stands still */
    bool loopback;            /* hear own frames (LBKM) */
    bool silent;              /* never drive the bus (SILM) */
    bool auto_recover;        /* leave bus-off without bxcan_recover() */
    uint32_t recover_wait_ms; /* stay off the bus this long first */
} bxcan_cfg_t;

typedef enum {
    BXCAN_OFF = 0,   /* not initialised, or init failed */
    BXCAN_RUNNING,   /* sending and receiving */
    BXCAN_BUS_OFF,   /* bus-off, waiting for the pause or for bxcan_recover() */
    BXCAN_REC_ENTER, /* recovery: asked for init mode */
    BXCAN_REC_LISTEN /* recovery: left init mode, counting 128 x 11 recessive bits */
} bxcan_state_t;

typedef struct {
    bxcan_msg_t msg;
    uint32_t key;
    uint32_t seq;
    bool busy;     /* handed to the hardware and not yet reported back */
    bool aborting; /* ABRQ was set */
    bool discard;  /* do not put it back in the queue after the abort */
} bxcan_slot_t;

/* Counters. Interrupts write them, so read them through bxcan_get_stats. */
typedef struct {
    uint32_t rx_frames;    /* taken from the FIFO into the ring */
    uint32_t rx_overruns;  /* times the FIFO overflowed; each lost at least one frame */
    uint32_t rx_ring_full; /* frames dropped because the main loop was too slow */
    uint32_t tx_ok;        /* acknowledged by at least one other node */
    uint32_t tx_requeued;  /* pulled out of a mailbox for a more urgent frame */
    uint32_t tx_discarded; /* thrown away by bus-off or bxcan_tx_flush */
    uint32_t irq_warning;  /* interrupts that saw each state begin */
    uint32_t irq_passive;
    uint32_t irq_bus_off;
    uint32_t recoveries;
} bxcan_stats_t;

typedef enum {
    BXCAN_N_RX = 0,
    BXCAN_N_OVERRUN,
    BXCAN_N_RING_FULL,
    BXCAN_N_TX_OK,
    BXCAN_N_REQUEUED,
    BXCAN_N_DISCARDED,
    BXCAN_N_WARNING,
    BXCAN_N_PASSIVE,
    BXCAN_N_BUS_OFF,
    BXCAN_N_RECOVERED,
    BXCAN_N_COUNT
} bxcan_counter_t;

typedef struct {
    bxcan_cfg_t cfg;
    bxcan_state_t state; /* main loop only */
    bool recover_asked;
    uint32_t since_ms; /* when the current state began */
    /* Main loop only. Gets a new number at each bus-off, at each bxcan_init, and when
     * bxcan_tx_flush throws at least one frame away. If it has not changed and bxcan_tx_has says
     * no, then every frame with that identifier was acknowledged. */
    uint32_t tx_drops;
    cl_status_t drop_why; /* CL_ERR_BUS_OFF, or CL_ERR_NO_ACK for the other two */
    bool rx_after_gap;    /* the frame that bxcan_recv gave out last comes after a gap */
    bxcan_ring_t rx;
    /* Shared by bxcan_send and the interrupts. Touch only with interrupts off. */
    bxcan_slot_t slot[BXCAN_MAILBOXES];
    size_t queued;
    uint32_t next_seq;
    uint8_t rx_gap; /* mark this many of the next received frames */
    _Atomic uint32_t n[BXCAN_N_COUNT];
} bxcan_t;

/* Set up the controller and join the bus. Blocks for at most three times timeout_ms. May be
 * called again to restart: frames not yet sent are dropped, frames in the receive FIFO are kept.
 * CL_ERR_TIMEOUT: no answer from the peripheral (is its clock on?), or the bus never showed
 * 11 recessive bits (no transceiver, stuck wire). The controller is then left in init
 * mode with its interrupts off.
 * During bus-off, CL_OK means that the recovery has started: call bxcan_poll until CL_OK. */
cl_status_t bxcan_init(bxcan_t *can, const bxcan_cfg_t *cfg);

/* Queue a classic frame. Never waits. CL_OK means "queued", not "sent": see bxcan_tx_idle.
 * CL_ERR_BUSY: queue full. CL_ERR_BUS_OFF: not on the bus. */
cl_status_t bxcan_send(bxcan_t *can, const can_frame_t *f);
/* Oldest received frame, or CL_AGAIN. If frames in front of it may be missing, can->rx_after_gap is
 * true: the FIFO or the ring was full, the node was bus-off, or bxcan_init was called. */
cl_status_t bxcan_recv(bxcan_t *can, can_frame_t *out);
/* true once every accepted frame was acknowledged or discarded. */
bool bxcan_tx_idle(const bxcan_t *can);
/* true while a frame with this identifier (and CAN_FLAG_EXT, CAN_FLAG_RTR) is not yet sent. */
bool bxcan_tx_has(const bxcan_t *can, uint32_t id, uint8_t flags);
/* Throw away everything not sent. A frame that is on the wire right now may still go out. */
void bxcan_tx_flush(bxcan_t *can);

/* Call every few milliseconds. Runs bus-off handling, never blocks. CL_OK: on the bus.
 * CL_ERR_BUS_OFF: off the bus and waiting. CL_AGAIN: recovering. */
cl_status_t bxcan_poll(bxcan_t *can);
/* Allow one recovery when auto_recover is off. CL_ERR_STATE if not bus-off. */
cl_status_t bxcan_recover(bxcan_t *can);

typedef struct {
    uint8_t tec; /* low 8 of 9 bits */
    uint8_t rec;
    uint8_t
        last_error; /* LEC: 0 none 1 stuff 2 form 3 no ack 4 bit recessive 5 bit dominant 6 CRC */
    bool warning;   /* a counter reached 96 */
    bool passive;   /* a counter went above 127 */
    bool bus_off;
} bxcan_errors_t;

bxcan_errors_t bxcan_errors(const bxcan_t *can);
bxcan_stats_t bxcan_get_stats(const bxcan_t *can);

void bxcan_irq_tx(bxcan_t *can);
void bxcan_irq_rx0(bxcan_t *can);
void bxcan_irq_sce(bxcan_t *can);

#endif
