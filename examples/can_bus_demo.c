/* Plays a short story on the simulated CAN bus and prints it as a candump-style
 * log, one line per event:
 *
 *   1. an "engine" node sends frame 0x100 every 10 ms,
 *   2. a "tester" sends a 20-byte request to an "ecu" over ISO-TP and the ecu
 *      answers with 40 bytes (so you see FF, FC and CF frames on the wire),
 *   3. three frames are damaged on the wire: error frames, then retransmits,
 *   4. the engine node is hit by repeated errors until it goes bus-off, then
 *      recovers and carries on.
 *
 * Usage: can_bus_demo [logfile]     (default: print to stdout)
 */
#include <stdio.h>
#include <string.h>

#include "canlite/can_bus.h"
#include "canlite/isotp.h"

typedef struct {
    FILE *out;
    unsigned lines;
} sink_t;

static void on_event(void *ctx, const can_event_t *ev) {
    sink_t *s = (sink_t *)ctx;
    char line[160];
    if (can_event_format(ev, "can0", line, sizeof(line)) > 0) {
        (void)fprintf(s->out, "%s\n", line);
        s->lines++;
    }
}

static uint32_t now_ms(const can_bus_t *bus) {
    return (uint32_t)(bus->now_ns / 1000000ULL);
}

typedef struct {
    can_bus_t bus;
    int engine;
    int tester;
    int ecu;
    isotp_t tester_tp;
    isotp_t ecu_tp;
    uint8_t tester_buf[256];
    uint8_t ecu_buf[256];
    uint32_t next_periodic_ms;
    uint8_t counter;
    bool engine_enabled;
} world_t;

/* One pass of every "firmware main loop" in the system, then one bus frame. */
static void world_step(world_t *w) {
    can_frame_t f;
    const uint32_t t = now_ms(&w->bus);
    if (w->engine_enabled && t >= w->next_periodic_ms &&
        w->bus.node[w->engine].state != CAN_NODE_BUS_OFF && w->bus.node[w->engine].tx_count == 0U) {
        memset(&f, 0, sizeof(f));
        f.id = 0x100;
        f.len = 8;
        f.data[0] = w->counter++;
        f.data[1] = 0x55;
        (void)can_bus_send(&w->bus, w->engine, &f);
        w->next_periodic_ms = t + 10U;
    }
    while (isotp_poll(&w->tester_tp, t, &f) == CL_OK) {
        (void)can_bus_send(&w->bus, w->tester, &f);
    }
    while (isotp_poll(&w->ecu_tp, t, &f) == CL_OK) {
        (void)can_bus_send(&w->bus, w->ecu, &f);
    }
    if (!can_bus_step(&w->bus)) {
        w->bus.now_ns += 100000ULL; /* idle: 100 us pass */
    }
    while (can_bus_recv(&w->bus, w->tester, &f) == CL_OK) {
        (void)isotp_on_frame(&w->tester_tp, &f, now_ms(&w->bus));
    }
    while (can_bus_recv(&w->bus, w->ecu, &f) == CL_OK) {
        (void)isotp_on_frame(&w->ecu_tp, &f, now_ms(&w->bus));
    }
    /* the ecu answers a request */
    const uint8_t *req;
    size_t req_len;
    if (isotp_rx_take(&w->ecu_tp, &req, &req_len) == CL_OK) {
        uint8_t resp[40];
        for (size_t i = 0; i < sizeof(resp); i++) {
            resp[i] = (uint8_t)(0x40U + i);
        }
        resp[0] = (uint8_t)(req[0] + 0x40U); /* positive response id, as in diagnostics */
        if (isotp_send(&w->ecu_tp, resp, sizeof(resp), now_ms(&w->bus)) == CL_OK) {
            isotp_rx_release(&w->ecu_tp);
        }
    }
}

static void run_for_ms(world_t *w, uint32_t ms) {
    const uint32_t end = now_ms(&w->bus) + ms;
    while (now_ms(&w->bus) < end) {
        world_step(w);
    }
}

int main(int argc, char **argv) {
    sink_t sink;
    sink.out = stdout;
    sink.lines = 0U;
    if (argc > 1) {
        sink.out = fopen(argv[1], "w");
        if (sink.out == NULL) {
            (void)fprintf(stderr, "cannot open %s\n", argv[1]);
            return 1;
        }
    }
    static world_t w;
    memset(&w, 0, sizeof(w));
    (void)can_bus_init(&w.bus, 500000);
    can_bus_set_event_sink(&w.bus, on_event, &sink);
    w.engine = can_bus_add_node(&w.bus, false);
    w.tester = can_bus_add_node(&w.bus, false);
    w.ecu = can_bus_add_node(&w.bus, false);
    isotp_cfg_t ct;
    memset(&ct, 0, sizeof(ct));
    ct.tx_id = 0x7E0;
    ct.rx_id = 0x7E8;
    ct.frame_len = 8;
    ct.pad_byte = 0xCC;
    ct.timeout_ms = 100;
    isotp_cfg_t ce = ct;
    ce.tx_id = 0x7E8;
    ce.rx_id = 0x7E0;
    ce.block_size = 3; /* the ecu asks for a flow control every 3 frames ... */
    ce.stmin = 1;      /* ... and 1 ms between frames */
    (void)isotp_init(&w.tester_tp, &ct, w.tester_buf, sizeof(w.tester_buf));
    (void)isotp_init(&w.ecu_tp, &ce, w.ecu_buf, sizeof(w.ecu_buf));
    w.engine_enabled = true;

    (void)fprintf(sink.out, "# canlite can_bus_demo: simulated bus, not real hardware\n");
    (void)fprintf(sink.out, "# 1: engine frames every 10 ms\n");
    run_for_ms(&w, 30);

    (void)fprintf(sink.out, "# 2: tester sends a 20-byte request, ecu answers with 40 bytes\n");
    uint8_t request[20];
    for (size_t i = 0; i < sizeof(request); i++) {
        request[i] = (uint8_t)(0x22U + i);
    }
    (void)isotp_send(&w.tester_tp, request, sizeof(request), now_ms(&w.bus));
    run_for_ms(&w, 60);
    const uint8_t *resp;
    size_t resp_len;
    if (isotp_rx_take(&w.tester_tp, &resp, &resp_len) == CL_OK) {
        (void)fprintf(sink.out, "# tester got %zu response bytes, first byte %02X\n", resp_len,
                      resp[0]);
        isotp_rx_release(&w.tester_tp);
    }

    (void)fprintf(sink.out, "# 3: bit 40 of the next 3 frames is flipped on the wire\n");
    can_bus_inject_bit_flip(&w.bus, 40, 3);
    run_for_ms(&w, 40);

    (void)fprintf(sink.out,
                  "# 4: errors keep hitting frame 0x100 until the engine node is bus-off\n");
    can_bus_inject_bit_flip(&w.bus, 40, 1000);
    run_for_ms(&w, 20);
    can_bus_inject_bit_flip(&w.bus, 0, 0);
    if (w.bus.node[w.engine].state == CAN_NODE_BUS_OFF) {
        (void)fprintf(sink.out, "# engine node is bus-off after %u errors, recovering\n",
                      w.bus.node[w.engine].tx_errors);
        (void)can_bus_recover(&w.bus, w.engine);
    }
    run_for_ms(&w, 30);
    (void)fprintf(sink.out, "# done: %u log lines\n", sink.lines);
    if (sink.out != stdout) {
        (void)fclose(sink.out);
    }
    return 0;
}
