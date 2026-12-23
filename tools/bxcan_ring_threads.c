/* The receive ring with a real second thread as the "interrupt", under ThreadSanitizer.
 *
 * On a chip the interrupt and the main loop share one core, so this is harder on the code than
 * the chip is. ThreadSanitizer reports a race if the message copy is not ordered by the
 * indexes, even on runs where the data happens to arrive intact. */
#include <pthread.h>
#include <stdio.h>
#include <string.h>

#include "bxcan_ring.h"

#define MESSAGES 300000U

static bxcan_msg_t buf[8];
static bxcan_ring_t ring = {.buf = buf, .mask = 7};

static void *producer(void *arg) {
    (void)arg;
    for (uint32_t i = 0; i < MESSAGES;) {
        bxcan_msg_t m = {.id = i, .len = 8};
        memset(m.data, (int)(i & 0xFFU), sizeof(m.data));
        if (bxcan_ring_push(&ring, &m)) {
            i++;
        }
    }
    return NULL;
}

int main(void) {
    pthread_t t;
    if (pthread_create(&t, NULL, producer, NULL) != 0) {
        return 2;
    }
    unsigned bad = 0;
    for (uint32_t i = 0; i < MESSAGES;) {
        bxcan_msg_t m;
        if (!bxcan_ring_pop(&ring, &m)) {
            continue;
        }
        bad += (m.id != i || m.data[0] != (uint8_t)i || m.data[7] != (uint8_t)i) ? 1U : 0U;
        i++;
    }
    (void)pthread_join(t, NULL);
    printf("bxcan-ring: %u messages between two threads, %u wrong\n", MESSAGES, bad);
    return (bad == 0U) ? 0 : 1;
}
