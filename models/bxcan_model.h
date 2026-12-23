/* A fake bxCAN controller for host tests: registers with the behaviour the driver relies on.
 *
 * It is written from the same reading of the manual as the driver (see
 * drivers/bxcan_regs.h). If that reading is wrong, both are wrong and the tests
 * still pass. That is why the driver also runs in Renode, whose model someone else wrote.
 *
 * Modelled: the init handshake with a delay, a missing peripheral and a stuck bus; write
 * protection of BTR, filters and full mailboxes (counted as violations); mailbox states with
 * abort; the order of mailboxes; write-1-to-clear flags; a three-deep FIFO with slow release and
 * overrun; 32-bit filters; ACK errors, TEC and REC flags, bus-off and its recovery; interrupt
 * lines. Not modelled: bits and time on the wire, sleep mode, FIFO 1, 16-bit filters, time stamps,
 * the counting rules of TEC and REC beyond a missing ACK.
 */
#ifndef CANLITE_BXCAN_MODEL_H
#define CANLITE_BXCAN_MODEL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "bxcan_regs.h"
#include "canlite/can.h"

#define BXM_IRQ_TX 1U
#define BXM_IRQ_RX0 2U
#define BXM_IRQ_SCE 4U

typedef enum { BXM_EMPTY = 0, BXM_PENDING, BXM_ON_WIRE } bxm_box_state_t;

typedef struct {
    uint32_t rir;
    uint32_t rdtr;
    uint32_t lo;
    uint32_t hi;
} bxm_msg_t;

typedef struct {
    bxcan_regs_t window; /* only its addresses are used; the values live below */
    uint32_t reg[sizeof(bxcan_regs_t) / 4U];
    bxm_box_state_t box[3];
    bool abort_asked[3];
    bxm_msg_t fifo[3];
    unsigned fifo_n;
    unsigned release_left; /* reads of RF0R until RFOM has done its work */
    unsigned mode_left;    /* reads of MSR until INAK follows INRQ */
    unsigned tec;
    unsigned rec;
    bool recovery_armed; /* init mode was entered and left since bus-off */
    unsigned recovery_left;
    unsigned violations; /* writes the real chip ignores or forbids */
    /* faults and delays a test can set */
    bool dead;               /* no clock: reads 0, ignores writes */
    bool bus_stuck_dominant; /* never sees 11 recessive bits */
    unsigned mode_delay;
    unsigned release_delay;
} bxcan_model_t;

void bxcan_model_init(bxcan_model_t *m);
/* Forget all models and hooks. Up to 4 models can exist at a time. */
void bxcan_model_reset_all(void);
/* Called after every register access of the driver: here a test lets hardware and
 * interrupts happen at the worst moment. irq_ok is false while the driver holds them off. */
void bxcan_model_set_hook(void (*hook)(void *ctx, bool irq_ok), void *ctx);

unsigned bxcan_model_irq_lines(const bxcan_model_t *m);
/* true if the node takes part in bus traffic. */
bool bxcan_model_on_bus(const bxcan_model_t *m);

/* The mailbox that would be sent next, or -1. */
int bxcan_model_next_box(const bxcan_model_t *m);
/* Move a mailbox to the wire, and end that transmission. *f may be NULL. */
int bxcan_model_tx_start(bxcan_model_t *m);
void bxcan_model_tx_end(bxcan_model_t *m, int box, bool ok);
void bxcan_model_box_frame(const bxcan_model_t *m, int box, can_frame_t *f);
/* A good frame arrives from the bus. true if a filter let it in. */
bool bxcan_model_rx(bxcan_model_t *m, const can_frame_t *f);
/* One whole frame slot between nodes: arbitration, ACK, delivery. Returns the sender, or -1 if
 * nobody had anything to send. *acked is false if no other node was there. */
int bxcan_model_bus(bxcan_model_t *const *nodes, size_t n, can_frame_t *sent, bool *acked);

void bxcan_model_set_counters(bxcan_model_t *m, unsigned tec, unsigned rec);
/* The bus is quiet for this many times 11 recessive bits. */
void bxcan_model_quiet(bxcan_model_t *m, unsigned times);

#endif
