/* Drives bus-off recovery on the canlite bus for tools/can_busoff_check.py, which holds
 * the expected times. This program knows nothing about groups of 11 bits.
 *
 * Input, one command per line on stdin:
 *   N                    new bus at 1 Mbit/s (1 bit = 1000 ns). Node 0 is driven to
 *                        bus-off, node 1 sends, node 2 receives. Prints "S <ns>".
 *   Q                    node 0 asks to recover
 *   F <ext> <id> <data>  node 1 sends one frame now. id is hex, data is hex or "-".
 *                        Prints "F <end_ns>".
 *   I <bits>             the bus is idle for this many bit times
 * Output, when node 0 is back: "R <ns>".
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "canlite/can_bus.h"

#define BIT_NS 1000U

static void fail(const char *what) {
    (void)fprintf(stderr, "can_busoff_sim: %s\n", what);
    exit(1);
}

static void on_event(void *ctx, const can_event_t *ev) {
    (void)ctx;
    if (ev->kind == CAN_EV_STATE && ev->node == 0 && ev->state == CAN_NODE_ACTIVE) {
        (void)printf("R %llu\n", (unsigned long long)ev->t_ns);
    }
}

static void start(can_bus_t *bus) {
    can_frame_t f;
    memset(&f, 0, sizeof(f));
    f.id = 0x123U;
    f.len = 8U;
    if (can_bus_init(bus, 1000000U) != CL_OK || can_bus_add_node(bus, false) != 0 ||
        can_bus_add_node(bus, false) != 1 || can_bus_add_node(bus, false) != 2 ||
        can_bus_send(bus, 0, &f) != CL_OK) {
        fail("cannot set up the bus");
    }
    can_bus_inject_bit_flip(bus, 30U, 32U);
    if (can_bus_run(bus, 32U) != 32U || bus->node[0].state != CAN_NODE_BUS_OFF) {
        fail("node 0 did not go bus-off");
    }
    bus->node[0].tx_count = 0U; /* drop the frame it was trying to send */
    can_bus_set_event_sink(bus, on_event, NULL);
}

static int hex_digit(char c) {
    static const char digits[] = "0123456789ABCDEF";
    const char *p = (c != '\0') ? strchr(digits, c) : NULL;
    return (p != NULL) ? (int)(p - digits) : -1;
}

static void send(can_bus_t *bus, int ext, unsigned id, const char *hex) {
    can_frame_t f;
    memset(&f, 0, sizeof(f));
    f.id = id;
    f.flags = (ext != 0) ? CAN_FLAG_EXT : 0U;
    if (strcmp(hex, "-") != 0) {
        for (; *hex != '\0'; hex += 2) {
            const int hi = hex_digit(hex[0]);
            const int lo = (hi >= 0) ? hex_digit(hex[1]) : -1;
            if (lo < 0 || f.len >= CAN_MAX_DATA_CLASSIC) {
                fail("bad data");
            }
            f.data[f.len] = (uint8_t)((unsigned)hi * 16U + (unsigned)lo);
            f.len++;
        }
    }
    can_frame_t got;
    if (can_bus_send(bus, 1, &f) != CL_OK || !can_bus_step(bus) ||
        can_bus_recv(bus, 2, &got) != CL_OK) {
        fail("frame did not get through");
    }
    (void)printf("F %llu\n", (unsigned long long)bus->now_ns);
}

int main(void) {
    static can_bus_t bus;
    char text[128];
    bool started = false;
    while (fgets(text, sizeof(text), stdin) != NULL) {
        if (text[0] == 'N') {
            start(&bus);
            started = true;
            (void)printf("S %llu\n", (unsigned long long)bus.now_ns);
        } else if (!started) {
            fail("no bus yet");
        } else if (text[0] == 'Q') {
            if (can_bus_request_recovery(&bus, 0) != CL_OK) {
                fail("request refused");
            }
        } else if (text[0] == 'F') {
            char *end = NULL;
            const long ext = strtol(&text[1], &end, 10);
            const unsigned long id = strtoul(end, &end, 16);
            char *hex = end + strspn(end, " ");
            hex[strcspn(hex, "\n")] = '\0';
            send(&bus, (int)ext, (unsigned)id, hex);
        } else if (text[0] == 'I') {
            const uint64_t bits = strtoul(&text[1], NULL, 10);
            if (can_bus_idle_until(&bus, bus.now_ns + bits * BIT_NS) != CL_OK) {
                fail("cannot idle");
            }
        } else {
            fail("unknown command");
        }
    }
    return 0;
}
