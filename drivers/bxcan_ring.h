/* A ring buffer between one interrupt handler (writes) and the main loop (reads).
 *
 * No lock is needed, because each index has one writer: only the interrupt moves head,
 * only the main loop moves tail. What is needed is order. The message must be in the
 * buffer before head says so, and it must be copied out before tail gives the slot back.
 *
 * volatile would not give that. The compiler must keep volatile accesses in order with
 * each other, but it may move the ordinary copy of the message across them. A release
 * store and an acquire load forbid exactly that move. On a Cortex-M4 they also emit a DMB
 * instruction, which one core does not need here, and which costs a few cycles.
 *
 * The indexes count up for ever and wrap at 2^32, so head - tail is always the fill level.
 * That needs a size that is a power of two.
 */
#ifndef CANLITE_BXCAN_RING_H
#define CANLITE_BXCAN_RING_H

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

/* One classic CAN frame in 16 bytes. can_frame_t has room for 64 data bytes, which is a
 * lot of RAM to waste per slot. */
typedef struct {
    uint32_t id;
    uint8_t flags; /* CAN_FLAG_EXT, CAN_FLAG_RTR */
    uint8_t len;
    uint8_t data[8];
    bool after_gap; /* receive only: frames in front of this one may be missing */
} bxcan_msg_t;

typedef struct {
    bxcan_msg_t *buf;
    uint32_t mask; /* size - 1 */
    _Atomic uint32_t head;
    _Atomic uint32_t tail;
} bxcan_ring_t;

/* Interrupt side. false: full, the message was not stored. */
static inline bool bxcan_ring_push(bxcan_ring_t *r, const bxcan_msg_t *m) {
    const uint32_t head = atomic_load_explicit(&r->head, memory_order_relaxed);
    const uint32_t tail = atomic_load_explicit(&r->tail, memory_order_acquire);
    if (head - tail > r->mask) {
        return false;
    }
    r->buf[head & r->mask] = *m;
    atomic_store_explicit(&r->head, head + 1U, memory_order_release);
    return true;
}

/* Main loop side. false: empty. */
static inline bool bxcan_ring_pop(bxcan_ring_t *r, bxcan_msg_t *m) {
    const uint32_t tail = atomic_load_explicit(&r->tail, memory_order_relaxed);
    const uint32_t head = atomic_load_explicit(&r->head, memory_order_acquire);
    if (head == tail) {
        return false;
    }
    *m = r->buf[tail & r->mask];
    atomic_store_explicit(&r->tail, tail + 1U, memory_order_release);
    return true;
}

#endif
