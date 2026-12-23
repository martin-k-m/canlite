/* Plays timed frame releases on the canlite bus and prints when each frame ends.
 * tools/can_rta_check.py drives it. It knows nothing about periods or bounds.
 *
 * Input, one command per line on stdin:
 *   S <bitrate> <0|1>               new bus: 7 senders and 1 receiver. 1 = every
 *                                   sender queues by priority, 0 = first in first out
 *   R <t_ns> <node> <ext> <id> <data>   a frame is queued at t_ns. Lines must be in time
 *                                   order. id is hex, data is hex or "-" for none
 *   X <n>                           damage attempt number n on this bus (0 is the first
 *                                   frame started). The sender must send it again, and
 *                                   31 bit times are added for the error frame, which the
 *                                   simulator itself does not model. Before any R.
 *   E                               play what is left, then print "E"
 *   L <ext> <id> <data>             print "L <bits>": the frame's length on the wire
 *                                   with stuff bits and the 3 bits of intermission
 * Output: "F <end_ns> <ext> <id>" per frame. The end includes the intermission.
 *         "D <ext> <id>" if the node's queue was full and the frame was dropped.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "canlite/can_bus.h"

#define SENDERS 7
#define INTERMISSION_BITS 3U
#define ERROR_BITS 31U /* as ERROR_BITS in tools/can_rta.py */
#define MAX_ERRORS 16  /* fewer than the 32 that would take one sender to bus-off */

static unsigned long attempt;                 /* frames started on this bus */
static unsigned long damaged[MAX_ERRORS];
static int ndamaged;
static bool damaging;                         /* this step's errors are ours */

static void fail(const char *what, unsigned long line) {
    (void)fprintf(stderr, "can_sched_sim: line %lu: %s\n", line, what);
    exit(1);
}

static void on_event(void *ctx, const can_event_t *ev) {
    (void)ctx;
    if (damaging) {
        if (ev->kind == CAN_EV_FRAME) {
            fail("a damaged frame was delivered", 0UL);
        }
        return; /* the error, and the sender going error-passive */
    }
    if (ev->kind != CAN_EV_FRAME) {
        fail("bus error in a run that must have none", 0UL);
    }
    (void)printf("F %llu %d %X\n", (unsigned long long)ev->t_ns,
                 (ev->frame.flags & CAN_FLAG_EXT) != 0U ? 1 : 0, (unsigned)ev->frame.id);
}

/* One frame slot, damaged if its number was asked for. */
static bool step(can_bus_t *bus) {
    damaging = false;
    for (int i = 0; i < ndamaged; i++) {
        damaging = damaging || damaged[i] == attempt;
    }
    if (damaging) {
        can_bus_inject_bit_flip(bus, 0U, 1U); /* the start bit: every receiver rejects it */
    }
    const bool ran = can_bus_step(bus);
    if (ran) {
        attempt++;
        if (damaging) {
            bus->now_ns += (uint64_t)ERROR_BITS * bus->bit_ns;
        }
    } else {
        can_bus_inject_bit_flip(bus, 0U, 0U);
    }
    damaging = false;
    return ran;
}

static int hex_digit(char c) {
    static const char digits[] = "0123456789ABCDEF";
    const char *p = (c != '\0') ? strchr(digits, c) : NULL;
    return (p != NULL) ? (int)(p - digits) : -1;
}

static bool parse_frame(int ext, unsigned id, const char *hex, can_frame_t *f) {
    memset(f, 0, sizeof(*f));
    f->id = id;
    f->flags = (ext != 0) ? CAN_FLAG_EXT : 0U;
    if (strcmp(hex, "-") != 0) {
        for (; *hex != '\0'; hex += 2) {
            const int hi = hex_digit(hex[0]);
            const int lo = (hi >= 0) ? hex_digit(hex[1]) : -1;
            if (lo < 0 || f->len >= CAN_MAX_DATA_CLASSIC) {
                return false;
            }
            f->data[f->len] = (uint8_t)((unsigned)hi * 16U + (unsigned)lo);
            f->len++;
        }
    }
    return can_frame_validate(f) == CL_OK;
}

static void start(can_bus_t *bus, unsigned bitrate, bool by_priority, unsigned long line) {
    if (can_bus_init(bus, bitrate) != CL_OK) {
        fail("bad bit rate", line);
    }
    can_bus_set_event_sink(bus, on_event, NULL);
    attempt = 0UL;
    ndamaged = 0;
    for (int i = 0; i <= SENDERS; i++) { /* the last node only listens and acknowledges */
        const int node = can_bus_add_node(bus, false);
        if (node != i || can_bus_set_tx_priority(bus, node, by_priority) != CL_OK) {
            fail("cannot set up the nodes", line);
        }
    }
}

int main(void) {
    static can_bus_t bus;
    char text[128];
    unsigned long line = 0UL;
    bool started = false;
    while (fgets(text, sizeof(text), stdin) != NULL) {
        line++;
        unsigned long long t = 0ULL;
        int node = 0;
        int ext = 0;
        unsigned num = 0U;
        char data[20];
        can_frame_t f;
        /* NOLINTBEGIN(cert-err34-c): input comes from our own script, fields are checked */
        if (sscanf(text, "R %llu %d %d %X %19s", &t, &node, &ext, &num, data) == 5) {
            if (!started || node < 0 || node >= SENDERS || !parse_frame(ext, num, data, &f)) {
                fail("bad release", line);
            }
            /* A frame that starts before t cannot see this release. One that starts at
             * t can, so stop stepping as soon as the bus reaches t. */
            while (bus.now_ns < t) {
                if (!step(&bus) && can_bus_idle_until(&bus, t) != CL_OK) {
                    fail("cannot idle", line);
                }
            }
            const cl_status_t st = can_bus_send(&bus, node, &f);
            if (st == CL_ERR_BUSY) {
                (void)printf("D %d %X\n", ext, num);
            } else if (st != CL_OK) {
                fail("send refused", line);
            }
        } else if (sscanf(text, "S %u %d", &num, &ext) == 2) {
            start(&bus, num, ext != 0, line);
            started = true;
        } else if (sscanf(text, "L %d %X %19s", &ext, &num, data) == 3) {
            can_bits_t bits;
            if (!parse_frame(ext, num, data, &f) || can_encode_bits(&f, true, &bits) != CL_OK) {
                fail("bad frame", line);
            }
            (void)printf("L %u\n", (unsigned)(bits.n + INTERMISSION_BITS));
        } else if (sscanf(text, "X %u", &num) == 1) {
            if (!started || ndamaged >= MAX_ERRORS) {
                fail("cannot damage", line);
            }
            damaged[ndamaged++] = num;
        } else if (text[0] == 'E' && started) {
            while (step(&bus)) {
            }
            (void)printf("E\n");
        } else {
            fail("unknown command", line);
        }
        /* NOLINTEND(cert-err34-c) */
    }
    return 0;
}
