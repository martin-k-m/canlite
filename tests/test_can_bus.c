#include <string.h>

#include "canlite/can_bus.h"
#include "minitest.h"
#include "tests.h"

typedef struct {
    can_event_t ev[64];
    unsigned n;
} log_t;

static void sink(void *ctx, const can_event_t *ev) {
    log_t *l = (log_t *)ctx;
    if (l->n < 64U) {
        l->ev[l->n] = *ev;
        l->n++;
    }
}

static can_frame_t mk(uint32_t id, uint8_t len, uint8_t seed) {
    can_frame_t f;
    memset(&f, 0, sizeof(f));
    f.id = id;
    f.len = len;
    for (uint8_t i = 0; i < len; i++) {
        f.data[i] = (uint8_t)(seed + i);
    }
    return f;
}

static void test_basic_delivery_and_time(void) {
    can_bus_t bus;
    log_t log = {.n = 0};
    REQUIRE(can_bus_init(&bus, 500000) == CL_OK);
    can_bus_set_event_sink(&bus, sink, &log);
    int a = can_bus_add_node(&bus, false);
    int b = can_bus_add_node(&bus, false);
    REQUIRE(a == 0 && b == 1);
    can_frame_t f = mk(0x123, 4, 0x10);
    CHECK(can_bus_send(&bus, a, &f) == CL_OK);
    CHECK(can_bus_step(&bus));
    CHECK(!can_bus_step(&bus)); /* idle now */
    can_frame_t got;
    CHECK(can_bus_recv(&bus, b, &got) == CL_OK);
    CHECK(can_frame_equal(&f, &got));
    CHECK(can_bus_recv(&bus, b, &got) == CL_AGAIN);
    CHECK(can_bus_recv(&bus, a, &got) == CL_AGAIN); /* the sender does not hear itself */
    CHECK(bus.node[a].tx_ok == 1 && bus.node[b].rx_ok == 1);
    REQUIRE(log.n == 1 && log.ev[0].kind == CAN_EV_FRAME);
    can_bits_t w;
    REQUIRE(can_encode_bits(&f, true, &w) == CL_OK);
    /* 2 us per bit at 500 kbit/s, plus 3 bits of intermission */
    CHECK(bus.now_ns == (uint64_t)(w.n + 3U) * 2000U);
    char line[96];
    size_t len = can_event_format(&log.ev[0], "can0", line, sizeof(line));
    CHECK(len > 0);
    CHECK(strncmp(line, "(0.0", 4) == 0);
    CHECK(strstr(line, " can0 123#10111213") != NULL);
}

static void test_arbitration_lowest_id_wins(void) {
    can_bus_t bus;
    log_t log = {.n = 0};
    REQUIRE(can_bus_init(&bus, 250000) == CL_OK);
    can_bus_set_event_sink(&bus, sink, &log);
    int n0 = can_bus_add_node(&bus, false);
    int n1 = can_bus_add_node(&bus, false);
    int n2 = can_bus_add_node(&bus, false);
    int mon = can_bus_add_node(&bus, true);
    static const uint32_t ids[3] = {0x300, 0x100, 0x200};
    const int nodes[3] = {n0, n1, n2};
    for (int i = 0; i < 3; i++) {
        can_frame_t f = mk(ids[i], 2, (uint8_t)i);
        REQUIRE(can_bus_send(&bus, nodes[i], &f) == CL_OK);
    }
    CHECK(can_bus_run(&bus, 10) == 3);
    REQUIRE(log.n == 3);
    CHECK(log.ev[0].frame.id == 0x100 && log.ev[0].node == n1);
    CHECK(log.ev[1].frame.id == 0x200 && log.ev[1].node == n2);
    CHECK(log.ev[2].frame.id == 0x300 && log.ev[2].node == n0);
    CHECK(bus.node[n0].arb_lost == 2); /* lost to 0x100, then to 0x200 */
    CHECK(bus.node[n1].arb_lost == 0);
    CHECK(bus.node[n2].arb_lost == 1);
    CHECK(bus.node[mon].rx_ok == 3 && bus.node[mon].tx_ok == 0);
    /* the monitor, a listen-only node, cannot send */
    can_frame_t f = mk(1, 0, 0);
    CHECK(can_bus_send(&bus, mon, &f) == CL_ERR_STATE);
}

static void test_extended_vs_standard_priority(void) {
    /* Same 11 high bits: the standard frame has IDE=0, the extended has SRR/IDE=1,
     * so the standard frame wins. */
    can_bus_t bus;
    log_t log = {.n = 0};
    REQUIRE(can_bus_init(&bus, 500000) == CL_OK);
    can_bus_set_event_sink(&bus, sink, &log);
    int a = can_bus_add_node(&bus, false);
    int b = can_bus_add_node(&bus, false);
    int c = can_bus_add_node(&bus, false);
    (void)c;
    can_frame_t std = mk(0x100, 1, 1);
    can_frame_t ext = mk(0x100U << 18U, 1, 2);
    ext.flags = CAN_FLAG_EXT;
    REQUIRE(can_bus_send(&bus, a, &ext) == CL_OK);
    REQUIRE(can_bus_send(&bus, b, &std) == CL_OK);
    can_bus_run(&bus, 5);
    REQUIRE(log.n == 2);
    CHECK((log.ev[0].frame.flags & CAN_FLAG_EXT) == 0);
    CHECK((log.ev[1].frame.flags & CAN_FLAG_EXT) != 0);
}

static void test_lone_node_goes_passive_not_bus_off(void) {
    can_bus_t bus;
    log_t log = {.n = 0};
    REQUIRE(can_bus_init(&bus, 500000) == CL_OK);
    can_bus_set_event_sink(&bus, sink, &log);
    int a = can_bus_add_node(&bus, false);
    can_frame_t f = mk(0x55, 1, 1);
    REQUIRE(can_bus_send(&bus, a, &f) == CL_OK);
    for (int i = 0; i < 100; i++) {
        CHECK(can_bus_step(&bus)); /* it keeps retrying */
    }
    CHECK(bus.node[a].state == CAN_NODE_PASSIVE);
    CHECK(bus.node[a].tec == 128);
    CHECK(bus.node[a].tx_ok == 0 && bus.node[a].tx_count == 1);
    /* a receiver appears: the frame goes through on the next step */
    int b = can_bus_add_node(&bus, false);
    CHECK(can_bus_step(&bus));
    can_frame_t got;
    CHECK(can_bus_recv(&bus, b, &got) == CL_OK);
    CHECK(bus.node[a].tec == 127 && bus.node[a].state == CAN_NODE_ACTIVE);
    CHECK(bus.node[a].tx_count == 0);
    CHECK(!can_bus_step(&bus));
}

static void test_listen_only_does_not_ack(void) {
    can_bus_t bus;
    REQUIRE(can_bus_init(&bus, 500000) == CL_OK);
    int a = can_bus_add_node(&bus, false);
    int m = can_bus_add_node(&bus, true);
    can_frame_t f = mk(0x42, 1, 1);
    REQUIRE(can_bus_send(&bus, a, &f) == CL_OK);
    CHECK(can_bus_step(&bus));
    CHECK(bus.node[a].tx_ok == 0 && bus.node[a].tec == 8); /* ACK error */
    CHECK(bus.node[m].rx_ok == 0);
}

static void test_bit_flips_drive_node_to_bus_off(void) {
    can_bus_t bus;
    log_t log = {.n = 0};
    REQUIRE(can_bus_init(&bus, 500000) == CL_OK);
    can_bus_set_event_sink(&bus, sink, &log);
    int a = can_bus_add_node(&bus, false);
    int b = can_bus_add_node(&bus, false);
    can_frame_t f = mk(0x123, 8, 0);
    REQUIRE(can_bus_send(&bus, a, &f) == CL_OK);
    can_bus_inject_bit_flip(&bus, 30, 1000);
    unsigned steps = 0;
    while (bus.node[a].state != CAN_NODE_BUS_OFF && steps < 100) {
        CHECK(can_bus_step(&bus));
        steps++;
        if (steps == 15) {
            CHECK(bus.node[a].state == CAN_NODE_ACTIVE && bus.node[a].tec == 120);
        }
        if (steps == 16) {
            CHECK(bus.node[a].state == CAN_NODE_PASSIVE && bus.node[a].tec == 128);
        }
    }
    CHECK(steps == 32);
    CHECK(bus.node[a].tec == 256);
    CHECK(bus.node[b].rec == 32);
    CHECK(bus.node[a].tx_errors == 32 && bus.node[a].tx_ok == 0);
    /* events: error, error, ... then passive state, ..., bus-off error + state */
    unsigned errors = 0;
    unsigned busoff_ev = 0;
    unsigned states = 0;
    for (unsigned i = 0; i < log.n; i++) {
        errors += (log.ev[i].kind == CAN_EV_ERROR) ? 1U : 0U;
        states += (log.ev[i].kind == CAN_EV_STATE) ? 1U : 0U;
        busoff_ev +=
            (log.ev[i].kind == CAN_EV_ERROR && (log.ev[i].err_class & CANB_ERR_BUSOFF) != 0) ? 1U
                                                                                             : 0U;
    }
    CHECK(errors == 33 && busoff_ev == 1 && states == 2); /* 32 bit errors + 1 bus-off */
    /* A bus-off node refuses new frames and takes part in nothing. */
    CHECK(can_bus_send(&bus, a, &f) == CL_ERR_BUS_OFF);
    CHECK(!can_bus_step(&bus));
    char line[96];
    can_event_t eo;
    memset(&eo, 0, sizeof(eo));
    eo.kind = CAN_EV_ERROR;
    eo.err_class = CANB_ERR_BUSOFF;
    CHECK(can_event_format(&eo, "can0", line, sizeof(line)) > 0);
    CHECK(strstr(line, "can0 20000040#0000000000000000") != NULL);

    /* Recovery costs 128 * 11 bit times and clears the counters. */
    uint64_t before = bus.now_ns;
    CHECK(can_bus_recover(&bus, a) == CL_OK);
    CHECK(bus.now_ns - before == (uint64_t)128 * 11 * 2000);
    CHECK(bus.node[a].state == CAN_NODE_ACTIVE && bus.node[a].tec == 0);
    CHECK(can_bus_recover(&bus, a) == CL_ERR_STATE);
    can_bus_inject_bit_flip(&bus, 0, 0);
    CHECK(can_bus_send(&bus, a, &f) == CL_OK);
    CHECK(can_bus_step(&bus));
    can_frame_t got;
    CHECK(can_bus_recv(&bus, b, &got) == CL_OK);
}

static void test_same_id_different_data_is_a_bit_error(void) {
    can_bus_t bus;
    REQUIRE(can_bus_init(&bus, 500000) == CL_OK);
    int a = can_bus_add_node(&bus, false);
    int b = can_bus_add_node(&bus, false);
    int c = can_bus_add_node(&bus, false);
    (void)c;
    can_frame_t fa = mk(0x77, 1, 0x00);
    can_frame_t fb = mk(0x77, 1, 0xFF);
    REQUIRE(can_bus_send(&bus, a, &fa) == CL_OK);
    REQUIRE(can_bus_send(&bus, b, &fb) == CL_OK);
    CHECK(can_bus_step(&bus));
    /* the node that sent a recessive bit where the other sent dominant */
    CHECK(bus.node[a].tec == 8 || bus.node[b].tec == 8);
    CHECK(bus.node[a].tx_ok == 0 && bus.node[b].tx_ok == 0);
}

static void test_queue_limits(void) {
    can_bus_t bus;
    REQUIRE(can_bus_init(&bus, 500000) == CL_OK);
    int a = can_bus_add_node(&bus, false);
    int b = can_bus_add_node(&bus, false);
    can_frame_t f = mk(1, 0, 0);
    for (unsigned i = 0; i < CAN_NODE_TXQ; i++) {
        f.id = i;
        CHECK(can_bus_send(&bus, a, &f) == CL_OK);
    }
    CHECK(can_bus_send(&bus, a, &f) == CL_ERR_BUSY);
    /* nobody reads node b: its queue fills and then drops */
    CHECK(can_bus_run(&bus, 100) == CAN_NODE_TXQ);
    for (unsigned i = 0; i < CAN_NODE_RXQ + 4U; i++) {
        f.id = 0x100 + i;
        CHECK(can_bus_send(&bus, a, &f) == CL_OK);
        CHECK(can_bus_step(&bus));
    }
    CHECK(bus.node[b].rx_count == CAN_NODE_RXQ);
    CHECK(bus.node[b].rx_dropped == CAN_NODE_TXQ + 4U + 0U);
    /* arguments */
    CHECK(can_bus_send(&bus, 5, &f) == CL_ERR_ARG);
    CHECK(can_bus_send(&bus, -1, &f) == CL_ERR_ARG);
    CHECK(can_bus_send(NULL, 0, &f) == CL_ERR_ARG);
    f.id = 0x1000;
    CHECK(can_bus_send(&bus, a, &f) == CL_ERR_RANGE);
    CHECK(can_bus_init(&bus, 10) == CL_ERR_RANGE);
}

static void test_fd_frames_on_the_bus(void) {
    can_bus_t bus;
    REQUIRE(can_bus_init(&bus, 1000000) == CL_OK);
    int a = can_bus_add_node(&bus, false);
    int b = can_bus_add_node(&bus, false);
    can_frame_t f = mk(0x7A0, 64, 0x80);
    f.flags = CAN_FLAG_FD | CAN_FLAG_BRS;
    REQUIRE(can_bus_send(&bus, a, &f) == CL_OK);
    CHECK(can_bus_step(&bus));
    can_frame_t got;
    CHECK(can_bus_recv(&bus, b, &got) == CL_OK);
    CHECK(can_frame_equal(&f, &got));
}

static void test_event_format_variants(void) {
    can_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.kind = CAN_EV_FRAME;
    ev.t_ns = 1234567000ULL;
    ev.frame = mk(0x1ABCDE01U, 3, 0xA0);
    ev.frame.flags = CAN_FLAG_EXT;
    char buf[200];
    CHECK(can_event_format(&ev, "vcan0", buf, sizeof(buf)) > 0);
    CHECK(strcmp(buf, "(1.234567) vcan0 1ABCDE01#A0A1A2") == 0);
    ev.frame = mk(0x321, 4, 0);
    ev.frame.flags = CAN_FLAG_RTR;
    CHECK(can_event_format(&ev, "vcan0", buf, sizeof(buf)) > 0);
    CHECK(strcmp(buf, "(1.234567) vcan0 321#R") == 0);
    ev.frame = mk(0x123, 12, 1);
    ev.frame.flags = CAN_FLAG_FD | CAN_FLAG_BRS;
    CHECK(can_event_format(&ev, "can0", buf, sizeof(buf)) > 0);
    CHECK(strcmp(buf, "(1.234567) can0 123##1"
                      "0102030405060708090A0B0C") == 0);
    ev.kind = CAN_EV_STATE;
    ev.node = 2;
    ev.state = CAN_NODE_PASSIVE;
    CHECK(can_event_format(&ev, "can0", buf, sizeof(buf)) > 0);
    CHECK(strcmp(buf, "# (1.234567) can0 node 2 is now error-passive") == 0);
    CHECK(can_event_format(&ev, "can0", buf, 8) == 0); /* too small */
    CHECK(can_event_format(NULL, "can0", buf, sizeof(buf)) == 0);
}

/* The order in which a priority queue sends must be the order the wire picks when the
 * same frames sit in separate nodes. Standard, extended and remote frames mixed. */
static void test_priority_queue_matches_the_wire(void) {
    static const uint32_t ids[7] = {0x300, 0x100U << 18U, 0x100, 0x0FF, 0x7FF, 0x100, 0x40001};
    static const uint8_t flags[7] = {0, CAN_FLAG_EXT, CAN_FLAG_RTR, 0, 0, 0, CAN_FLAG_EXT};
    static const int want[7] = {6, 3, 5, 2, 1, 0, 4};
    can_bus_t one;
    can_bus_t many;
    log_t log_one = {.n = 0};
    log_t log_many = {.n = 0};
    REQUIRE(can_bus_init(&one, 500000) == CL_OK && can_bus_init(&many, 500000) == CL_OK);
    can_bus_set_event_sink(&one, sink, &log_one);
    can_bus_set_event_sink(&many, sink, &log_many);
    REQUIRE(can_bus_add_node(&one, false) == 0);
    REQUIRE(can_bus_add_node(&one, false) == 1);
    CHECK(can_bus_set_tx_priority(&one, 0, true) == CL_OK);
    CHECK(can_bus_set_tx_priority(&one, 5, true) == CL_ERR_ARG);
    for (int i = 0; i < 7; i++) {
        can_frame_t f = mk(ids[i], 2, (uint8_t)i);
        f.flags = flags[i];
        const int node = can_bus_add_node(&many, false);
        CHECK(can_bus_send(&one, 0, &f) == CL_OK);
        CHECK(can_bus_send(&many, node, &f) == CL_OK);
    }
    CHECK(can_bus_set_tx_priority(&one, 0, false) == CL_ERR_STATE);
    CHECK(can_bus_run(&one, 20) == 7 && can_bus_run(&many, 20) == 7);
    REQUIRE(log_one.n == 7 && log_many.n == 7);
    for (unsigned i = 0; i < 7U; i++) {
        CHECK(log_many.ev[i].node == want[i]);
        CHECK(can_frame_equal(&log_one.ev[i].frame, &log_many.ev[i].frame));
    }
}

/* Same id: oldest first. A late urgent frame overtakes, also when the ring wraps. */
static void test_priority_queue_is_stable_and_wraps(void) {
    can_bus_t bus;
    log_t log = {.n = 0};
    REQUIRE(can_bus_init(&bus, 500000) == CL_OK);
    can_bus_set_event_sink(&bus, sink, &log);
    REQUIRE(can_bus_add_node(&bus, false) == 0);
    REQUIRE(can_bus_add_node(&bus, false) == 1);
    REQUIRE(can_bus_set_tx_priority(&bus, 0, true) == CL_OK);
    for (uint8_t i = 0; i < 6U; i++) {
        can_frame_t f = mk(0x200, 1, i);
        CHECK(can_bus_send(&bus, 0, &f) == CL_OK);
    }
    CHECK(can_bus_run(&bus, 4) == 4);
    for (uint8_t i = 6; i < 11U; i++) {
        can_frame_t f = mk(0x200, 1, i);
        CHECK(can_bus_send(&bus, 0, &f) == CL_OK);
    }
    can_frame_t urgent = mk(0x001, 1, 99);
    CHECK(can_bus_send(&bus, 0, &urgent) == CL_OK);
    CHECK(can_bus_send(&bus, 0, &urgent) == CL_ERR_BUSY);
    CHECK(can_bus_run(&bus, 20) == 8);
    REQUIRE(log.n == 12);
    CHECK(log.ev[4].frame.id == 0x001);
    for (unsigned i = 0; i < 11U; i++) {
        CHECK(log.ev[i < 4U ? i : i + 1U].frame.data[0] == i);
    }
}

static void test_idle_until(void) {
    can_bus_t bus;
    REQUIRE(can_bus_init(&bus, 500000) == CL_OK);
    REQUIRE(can_bus_add_node(&bus, false) == 0);
    REQUIRE(can_bus_add_node(&bus, false) == 1);
    CHECK(can_bus_idle_until(NULL, 5) == CL_ERR_ARG);
    CHECK(can_bus_idle_until(&bus, 5000) == CL_OK);
    CHECK(bus.now_ns == 5000);
    CHECK(can_bus_idle_until(&bus, 4999) == CL_ERR_RANGE);
    can_frame_t f = mk(0x10, 0, 0);
    CHECK(can_bus_send(&bus, 0, &f) == CL_OK);
    CHECK(can_bus_idle_until(&bus, 9000) == CL_ERR_STATE);
    CHECK(bus.now_ns == 5000);
}

/* Node 0 is driven to bus-off and keeps its frame queued if keep is true. Nodes 1 and 2
 * stay healthy. */
static bool bus_off_setup(can_bus_t *bus, bool keep) {
    if (can_bus_init(bus, 500000) != CL_OK) {
        return false;
    }
    for (int i = 0; i < 3; i++) {
        if (can_bus_add_node(bus, false) != i) {
            return false;
        }
    }
    can_frame_t f = mk(0x123, 8, 0);
    if (can_bus_send(bus, 0, &f) != CL_OK) {
        return false;
    }
    can_bus_inject_bit_flip(bus, 30, 32);
    if (can_bus_run(bus, 32) != 32) {
        return false;
    }
    if (!keep) {
        bus->node[0].tx_count = 0U;
    }
    return bus->node[0].state == CAN_NODE_BUS_OFF;
}

static bool send_one(can_bus_t *bus) {
    can_frame_t f = mk(0x200, 2, 7);
    return can_bus_send(bus, 1, &f) == CL_OK && can_bus_step(bus);
}

/* 128 groups of 11 recessive bits, one per frame on a bus with no idle time. */
static void test_recovery_on_a_busy_bus_takes_128_frames(void) {
    static can_bus_t bus;
    log_t log = {.n = 0};
    REQUIRE(bus_off_setup(&bus, false));
    CHECK(can_bus_request_recovery(&bus, 0) == CL_OK);
    CHECK(can_bus_request_recovery(&bus, 0) == CL_ERR_BUSY);
    can_bus_set_event_sink(&bus, sink, &log);
    for (int i = 0; i < 127; i++) {
        REQUIRE(send_one(&bus));
        can_frame_t got;
        REQUIRE(can_bus_recv(&bus, 2, &got) == CL_OK);
    }
    CHECK(bus.node[0].state == CAN_NODE_BUS_OFF && bus.node[0].recovery_count == 127);
    CHECK(bus.node[0].rx_ok == 0); /* it takes no part meanwhile */
    log.n = 0;
    REQUIRE(send_one(&bus));
    CHECK(bus.node[0].state == CAN_NODE_ACTIVE && bus.node[0].tec == 0);
    REQUIRE(log.n == 2 && log.ev[1].kind == CAN_EV_STATE);
    CHECK(log.ev[1].t_ns == bus.now_ns && log.ev[1].node == 0);
    CHECK(bus.node[0].rx_ok == 0); /* the 128th frame itself was not received */
    REQUIRE(send_one(&bus));
    CHECK(bus.node[0].rx_ok == 1);
}

static void test_recovery_counts_idle_groups(void) {
    static can_bus_t bus;
    log_t log = {.n = 0};
    REQUIRE(bus_off_setup(&bus, false));
    CHECK(can_bus_request_recovery(&bus, 0) == CL_OK);
    /* 10 idle bits, then a start bit: the short run is lost. */
    CHECK(can_bus_idle_until(&bus, bus.now_ns + (uint64_t)10 * 2000) == CL_OK);
    REQUIRE(send_one(&bus));
    CHECK(can_bus_idle_until(&bus, bus.now_ns + (uint64_t)2000) == CL_OK);
    CHECK(bus.node[0].recovery_count == 1);
    /* a run split over two calls adds up: 1 + 10 bits is one group */
    CHECK(can_bus_idle_until(&bus, bus.now_ns + (uint64_t)10 * 2000) == CL_OK);
    CHECK(bus.node[0].recovery_count == 2);
    can_bus_set_event_sink(&bus, sink, &log);
    const uint64_t back = bus.now_ns + (uint64_t)126 * 11 * 2000;
    CHECK(can_bus_idle_until(&bus, back - 1U) == CL_OK);
    CHECK(bus.node[0].state == CAN_NODE_BUS_OFF && log.n == 0);
    CHECK(can_bus_idle_until(&bus, back + 5000U) == CL_OK);
    CHECK(bus.node[0].state == CAN_NODE_ACTIVE && bus.now_ns == back + 5000U);
    REQUIRE(log.n == 1);
    CHECK(log.ev[0].t_ns == back);
}

static void test_damaged_frames_count_towards_recovery(void) {
    static can_bus_t bus;
    REQUIRE(bus_off_setup(&bus, false));
    CHECK(can_bus_request_recovery(&bus, 0) == CL_OK);
    can_bus_inject_bit_flip(&bus, 30, 3); /* receivers see an error */
    can_frame_t f = mk(0x200, 2, 7);
    REQUIRE(can_bus_send(&bus, 1, &f) == CL_OK);
    CHECK(can_bus_run(&bus, 10) == 4);
    CHECK(bus.node[0].recovery_count == 4);
    can_frame_t g = mk(0x200, 2, 0xF0); /* same id, other data: a bit error */
    REQUIRE(can_bus_send(&bus, 1, &f) == CL_OK && can_bus_send(&bus, 2, &g) == CL_OK);
    CHECK(can_bus_step(&bus));
    CHECK(bus.node[0].recovery_count == 5);
}

static void test_recovery_with_a_frame_waiting(void) {
    static can_bus_t bus;
    REQUIRE(bus_off_setup(&bus, true));
    const uint64_t back = bus.now_ns + (uint64_t)128 * 11 * 2000;
    CHECK(can_bus_request_recovery(&bus, 0) == CL_OK);
    CHECK(can_bus_idle_until(&bus, back + 100000U) == CL_AGAIN);
    CHECK(bus.now_ns == back && bus.node[0].state == CAN_NODE_ACTIVE);
    CHECK(can_bus_step(&bus));
    CHECK(bus.node[0].tx_ok == 1);
}

static void test_recover_shortcut_needs_a_quiet_bus(void) {
    static can_bus_t bus;
    REQUIRE(bus_off_setup(&bus, false));
    can_frame_t f = mk(0x200, 2, 7);
    REQUIRE(can_bus_send(&bus, 1, &f) == CL_OK);
    CHECK(can_bus_recover(&bus, 0) == CL_ERR_STATE);
    CHECK(bus.node[0].state == CAN_NODE_BUS_OFF);
    CHECK(can_bus_request_recovery(&bus, 0) == CL_OK);
    CHECK(can_bus_step(&bus));
    /* one group already counted by that frame, so 127 are left */
    const uint64_t before = bus.now_ns;
    CHECK(can_bus_recover(&bus, 0) == CL_OK);
    CHECK(bus.now_ns - before == (uint64_t)127 * 11 * 2000);
    CHECK(can_bus_request_recovery(&bus, 0) == CL_ERR_STATE);
    CHECK(can_bus_request_recovery(&bus, 7) == CL_ERR_ARG);
}

/* Node 0 waits with a frame queued and comes back first, so the shortcut for node 1
 * stops there: the bus is no longer quiet. */
static void test_recover_stops_when_another_node_comes_back(void) {
    static can_bus_t bus;
    REQUIRE(bus_off_setup(&bus, true));
    can_frame_t f = mk(0x200, 8, 0);
    REQUIRE(can_bus_send(&bus, 1, &f) == CL_OK);
    can_bus_inject_bit_flip(&bus, 30, 32);
    REQUIRE(can_bus_run(&bus, 32) == 32 && bus.node[1].state == CAN_NODE_BUS_OFF);
    bus.node[1].tx_count = 0U;
    REQUIRE(can_bus_request_recovery(&bus, 0) == CL_OK);
    const uint64_t back = bus.now_ns + (uint64_t)128 * 11 * 2000;
    REQUIRE(can_bus_idle_until(&bus, bus.now_ns + (uint64_t)11 * 2000) == CL_OK);
    CHECK(can_bus_recover(&bus, 1) == CL_AGAIN);
    CHECK(bus.now_ns == back && bus.node[0].state == CAN_NODE_ACTIVE);
    CHECK(bus.node[1].state == CAN_NODE_BUS_OFF && bus.node[1].recovery_count == 127);
}

/* Rule 8. Five senders go bus-off one after another: a receiver collects 160 errors. */
static void test_passive_receiver_drops_to_127_on_success(void) {
    static can_bus_t bus;
    REQUIRE(can_bus_init(&bus, 500000) == CL_OK);
    for (int i = 0; i < 7; i++) {
        REQUIRE(can_bus_add_node(&bus, false) == i);
    }
    for (int i = 0; i < 5; i++) {
        can_frame_t f = mk(0x100 + (uint32_t)i, 8, 0);
        REQUIRE(can_bus_send(&bus, i, &f) == CL_OK);
        can_bus_inject_bit_flip(&bus, 30, 32);
        REQUIRE(can_bus_run(&bus, 32) == 32);
    }
    CHECK(bus.node[6].rec == 160 && bus.node[6].state == CAN_NODE_PASSIVE);
    can_frame_t f = mk(0x300, 1, 1);
    REQUIRE(can_bus_send(&bus, 5, &f) == CL_OK);
    CHECK(can_bus_step(&bus));
    CHECK(bus.node[6].rec == 127 && bus.node[6].state == CAN_NODE_ACTIVE);
}

void run_can_bus_tests(void) {
    RUN(test_recovery_on_a_busy_bus_takes_128_frames);
    RUN(test_recovery_counts_idle_groups);
    RUN(test_damaged_frames_count_towards_recovery);
    RUN(test_recovery_with_a_frame_waiting);
    RUN(test_recover_shortcut_needs_a_quiet_bus);
    RUN(test_recover_stops_when_another_node_comes_back);
    RUN(test_passive_receiver_drops_to_127_on_success);
    RUN(test_basic_delivery_and_time);
    RUN(test_arbitration_lowest_id_wins);
    RUN(test_extended_vs_standard_priority);
    RUN(test_lone_node_goes_passive_not_bus_off);
    RUN(test_listen_only_does_not_ack);
    RUN(test_bit_flips_drive_node_to_bus_off);
    RUN(test_same_id_different_data_is_a_bit_error);
    RUN(test_queue_limits);
    RUN(test_fd_frames_on_the_bus);
    RUN(test_event_format_variants);
    RUN(test_priority_queue_matches_the_wire);
    RUN(test_priority_queue_is_stable_and_wraps);
    RUN(test_idle_until);
}
