#include "canlite/can_bus.h"

#include <stdio.h>
#include <string.h>

/* ----------------------------------------------------------- small helpers */

static bool node_ok(const can_bus_t *bus, int node) {
    return bus != NULL && node >= 0 && (unsigned)node < CAN_BUS_MAX_NODES &&
           bus->node[node].attached;
}

static void emit(can_bus_t *bus, can_event_kind_t kind, int node, const can_frame_t *f,
                 uint32_t err_class, can_node_state_t state) {
    if (bus->on_event == NULL) {
        return;
    }
    can_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.kind = kind;
    ev.t_ns = bus->now_ns;
    ev.node = node;
    if (f != NULL) {
        ev.frame = *f;
    }
    ev.err_class = err_class;
    ev.state = state;
    bus->on_event(bus->event_ctx, &ev);
}

#define RECOVERY_GROUP_BITS 11U
#define RECOVERY_GROUPS 128U

/* Counters decide the state: > 255 TEC is bus-off, > 127 on either is passive. */
static void update_state(can_bus_t *bus, int idx) {
    can_node_t *n = &bus->node[idx];
    if (n->state == CAN_NODE_BUS_OFF) {
        return; /* only a finished recovery leaves bus-off */
    }
    can_node_state_t next = CAN_NODE_ACTIVE;
    if (n->tec > 255U) {
        next = CAN_NODE_BUS_OFF;
    } else if (n->tec > 127U || n->rec > 127U) {
        next = CAN_NODE_PASSIVE;
    }
    if (next == n->state) {
        return;
    }
    n->state = next;
    if (next == CAN_NODE_BUS_OFF) {
        emit(bus, CAN_EV_ERROR, idx, NULL, CANB_ERR_BUSOFF, next);
    }
    emit(bus, CAN_EV_STATE, idx, NULL, 0U, next);
}

static void finish_recovery(can_bus_t *bus, int idx) {
    can_node_t *n = &bus->node[idx];
    n->recovering = false;
    n->tec = 0U;
    n->rec = 0U;
    n->state = CAN_NODE_ACTIVE;
    emit(bus, CAN_EV_STATE, idx, NULL, 0U, CAN_NODE_ACTIVE);
}

/* A frame slot ended: every recovering node saw one group of 11 recessive bits. Any
 * shorter run of idle bits before the frame was cut off by its start bit. */
static void recovery_frame_slot(can_bus_t *bus) {
    for (unsigned i = 0; i < CAN_BUS_MAX_NODES; i++) {
        can_node_t *n = &bus->node[i];
        if (!n->recovering) {
            continue;
        }
        n->recovery_ns = 0U;
        n->recovery_count++;
        if (n->recovery_count >= RECOVERY_GROUPS) {
            finish_recovery(bus, (int)i);
        }
    }
}

/* Idle time left until this node has seen all its groups. */
static uint64_t recovery_left_ns(const can_bus_t *bus, const can_node_t *n) {
    const uint64_t group = (uint64_t)RECOVERY_GROUP_BITS * bus->bit_ns;
    return ((uint64_t)(RECOVERY_GROUPS - n->recovery_count) * group) - n->recovery_ns;
}

/* The bus is idle (recessive) for dt nanoseconds. */
static void pass_idle(can_bus_t *bus, uint64_t dt) {
    const uint64_t group = (uint64_t)RECOVERY_GROUP_BITS * bus->bit_ns;
    bus->now_ns += dt;
    for (unsigned i = 0; i < CAN_BUS_MAX_NODES; i++) {
        can_node_t *n = &bus->node[i];
        if (!n->recovering) {
            continue;
        }
        if (dt >= recovery_left_ns(bus, n)) {
            finish_recovery(bus, (int)i);
        } else {
            const uint64_t total = n->recovery_ns + dt;
            n->recovery_count = (uint16_t)(n->recovery_count + (uint16_t)(total / group));
            n->recovery_ns = total % group;
        }
    }
}

static void tx_pop(can_node_t *n) {
    if (n->tx_count > 0U) {
        n->tx_head = (uint8_t)((n->tx_head + 1U) % CAN_NODE_TXQ);
        n->tx_count--;
    }
}

static void rx_push(can_node_t *n, const can_frame_t *f) {
    if (n->rx_count >= CAN_NODE_RXQ) {
        n->rx_dropped++;
        return;
    }
    n->rxq[(n->rx_head + n->rx_count) % CAN_NODE_RXQ] = *f;
    n->rx_count++;
}

/* The arbitration field as one number, first wire bit on top. The smaller number
 * wins the bus: ID A, RTR or SRR, IDE, ID B, RTR of an extended frame. */
static uint32_t arb_key(const can_frame_t *f) {
    const uint32_t rtr = ((f->flags & CAN_FLAG_RTR) != 0U) ? 1U : 0U;
    if ((f->flags & CAN_FLAG_EXT) == 0U) {
        return (f->id << 21U) | (rtr << 20U);
    }
    return ((f->id >> 18U) << 21U) | (3U << 19U) | ((f->id & 0x3FFFFU) << 1U) | rtr;
}

/* ------------------------------------------------------------- public API */

cl_status_t can_bus_init(can_bus_t *bus, uint32_t bitrate) {
    if (bus == NULL) {
        return CL_ERR_ARG;
    }
    if (bitrate < 1000U || bitrate > 8000000U) {
        return CL_ERR_RANGE;
    }
    memset(bus, 0, sizeof(*bus));
    bus->bit_ns = 1000000000U / bitrate;
    return CL_OK;
}

void can_bus_set_event_sink(can_bus_t *bus, can_event_fn fn, void *ctx) {
    if (bus != NULL) {
        bus->on_event = fn;
        bus->event_ctx = ctx;
    }
}

int can_bus_add_node(can_bus_t *bus, bool listen_only) {
    if (bus == NULL) {
        return CL_ERR_ARG; /* enum constants are ints in C */
    }
    for (unsigned i = 0; i < CAN_BUS_MAX_NODES; i++) {
        if (!bus->node[i].attached) {
            memset(&bus->node[i], 0, sizeof(bus->node[i]));
            bus->node[i].attached = true;
            bus->node[i].listen_only = listen_only;
            bus->node[i].state = CAN_NODE_ACTIVE;
            return (int)i;
        }
    }
    return CL_ERR_RANGE;
}

cl_status_t can_bus_send(can_bus_t *bus, int node, const can_frame_t *f) {
    if (!node_ok(bus, node) || f == NULL) {
        return CL_ERR_ARG;
    }
    can_node_t *n = &bus->node[node];
    if (n->listen_only) {
        return CL_ERR_STATE;
    }
    if (n->state == CAN_NODE_BUS_OFF) {
        return CL_ERR_BUS_OFF;
    }
    cl_status_t st = can_frame_validate(f);
    if (st != CL_OK) {
        return st;
    }
    if (n->tx_count >= CAN_NODE_TXQ) {
        return CL_ERR_BUSY;
    }
    unsigned pos = n->tx_count;
    while (n->tx_by_priority && pos > 0U) {
        const can_frame_t *before = &n->txq[(n->tx_head + pos - 1U) % CAN_NODE_TXQ];
        if (arb_key(before) <= arb_key(f)) {
            break;
        }
        n->txq[(n->tx_head + pos) % CAN_NODE_TXQ] = *before; /* move it one place back */
        pos--;
    }
    n->txq[(n->tx_head + pos) % CAN_NODE_TXQ] = *f;
    n->tx_count++;
    return CL_OK;
}

cl_status_t can_bus_set_tx_priority(can_bus_t *bus, int node, bool by_priority) {
    if (!node_ok(bus, node)) {
        return CL_ERR_ARG;
    }
    if (bus->node[node].tx_count > 0U) {
        return CL_ERR_STATE;
    }
    bus->node[node].tx_by_priority = by_priority;
    return CL_OK;
}

cl_status_t can_bus_idle_until(can_bus_t *bus, uint64_t t_ns) {
    if (bus == NULL) {
        return CL_ERR_ARG;
    }
    if (t_ns < bus->now_ns) {
        return CL_ERR_RANGE;
    }
    for (unsigned i = 0; i < CAN_BUS_MAX_NODES; i++) {
        const can_node_t *n = &bus->node[i];
        if (n->attached && n->state != CAN_NODE_BUS_OFF && n->tx_count > 0U) {
            return CL_ERR_STATE;
        }
    }
    /* Stop at each recovery on the way, so its event carries the right time. */
    while (bus->now_ns < t_ns) {
        uint64_t dt = t_ns - bus->now_ns;
        bool frames_waiting = false;
        for (unsigned i = 0; i < CAN_BUS_MAX_NODES; i++) {
            const can_node_t *n = &bus->node[i];
            if (!n->recovering) {
                continue;
            }
            const uint64_t left = recovery_left_ns(bus, n);
            if (left < dt) {
                dt = left;
                frames_waiting = n->tx_count > 0U;
            } else if (left == dt) {
                frames_waiting = frames_waiting || n->tx_count > 0U;
            }
        }
        pass_idle(bus, dt);
        if (frames_waiting && bus->now_ns < t_ns) {
            return CL_AGAIN;
        }
    }
    return CL_OK;
}

cl_status_t can_bus_recv(can_bus_t *bus, int node, can_frame_t *out) {
    if (!node_ok(bus, node) || out == NULL) {
        return CL_ERR_ARG;
    }
    can_node_t *n = &bus->node[node];
    if (n->rx_count == 0U) {
        return CL_AGAIN;
    }
    *out = n->rxq[n->rx_head];
    n->rx_head = (uint8_t)((n->rx_head + 1U) % CAN_NODE_RXQ);
    n->rx_count--;
    return CL_OK;
}

void can_bus_inject_bit_flip(can_bus_t *bus, size_t bit_index, uint32_t count) {
    if (bus != NULL) {
        bus->flip_bit = bit_index;
        bus->flip_count = count;
    }
}

cl_status_t can_bus_request_recovery(can_bus_t *bus, int node) {
    if (!node_ok(bus, node)) {
        return CL_ERR_ARG;
    }
    can_node_t *n = &bus->node[node];
    if (n->state != CAN_NODE_BUS_OFF) {
        return CL_ERR_STATE;
    }
    if (n->recovering) {
        return CL_ERR_BUSY;
    }
    n->recovering = true;
    n->recovery_count = 0U;
    n->recovery_ns = 0U;
    return CL_OK;
}

cl_status_t can_bus_recover(can_bus_t *bus, int node) {
    if (!node_ok(bus, node)) {
        return CL_ERR_ARG;
    }
    const can_node_t *n = &bus->node[node];
    if (n->state != CAN_NODE_BUS_OFF) {
        return CL_ERR_STATE;
    }
    for (unsigned i = 0; i < CAN_BUS_MAX_NODES; i++) {
        const can_node_t *other = &bus->node[i];
        if (other->attached && other->state != CAN_NODE_BUS_OFF && other->tx_count > 0U) {
            return CL_ERR_STATE;
        }
    }
    if (!n->recovering) {
        (void)can_bus_request_recovery(bus, node);
    }
    return can_bus_idle_until(bus, bus->now_ns + recovery_left_ns(bus, n));
}

/* ---------------------------------------------------------- one frame slot */

/* Everyone who is not sending, is attached and not bus-off, hears the frame. */
static bool is_receiver(const can_bus_t *bus, const bool *sending, unsigned i) {
    return bus->node[i].attached && !sending[i] && bus->node[i].state != CAN_NODE_BUS_OFF;
}

/* A bit error or a frame error: transmitters pay 8, receivers that noticed pay 1. */
static void frame_error(can_bus_t *bus, const bool *sending, uint32_t err_class) {
    for (unsigned i = 0; i < CAN_BUS_MAX_NODES; i++) {
        can_node_t *n = &bus->node[i];
        if (!n->attached || n->state == CAN_NODE_BUS_OFF) {
            continue;
        }
        if (sending[i]) {
            n->tec = (uint16_t)(n->tec + 8U);
            n->tx_errors++;
            emit(bus, CAN_EV_ERROR, (int)i, NULL, err_class, n->state);
        } else {
            n->rec = (uint16_t)(n->rec + 1U);
        }
    }
    for (unsigned i = 0; i < CAN_BUS_MAX_NODES; i++) {
        update_state(bus, (int)i);
    }
}

static bool play_slot(can_bus_t *bus) {
    can_bits_t stream[CAN_BUS_MAX_NODES];
    bool sending[CAN_BUS_MAX_NODES] = {false};
    unsigned nsend = 0U;
    size_t longest = 0U;

    for (unsigned i = 0; i < CAN_BUS_MAX_NODES; i++) {
        can_node_t *n = &bus->node[i];
        if (!n->attached || n->state == CAN_NODE_BUS_OFF || n->tx_count == 0U) {
            continue;
        }
        if (can_encode_bits(&n->txq[n->tx_head], false, &stream[i]) != CL_OK) {
            tx_pop(n); /* cannot happen: can_bus_send validates. Drop it anyway. */
            continue;
        }
        sending[i] = true;
        nsend++;
        if (stream[i].n > longest) {
            longest = stream[i].n;
        }
    }
    if (nsend == 0U) {
        return false;
    }

    /* Play the wire. Every sender puts its bit out; the wire is the AND. */
    size_t bits_played = 0U;
    bool bit_error = false;
    for (size_t t = 0; t < longest && !bit_error; t++) {
        uint8_t wire = 1U;
        for (unsigned i = 0; i < CAN_BUS_MAX_NODES; i++) {
            if (sending[i]) {
                const uint8_t b = (t < stream[i].n) ? stream[i].bits[t] : 1U;
                wire = (uint8_t)(wire & b);
            }
        }
        bits_played = t + 1U;
        for (unsigned i = 0; i < CAN_BUS_MAX_NODES; i++) {
            if (!sending[i]) {
                continue;
            }
            const uint8_t b = (t < stream[i].n) ? stream[i].bits[t] : 1U;
            if (b == 1U && wire == 0U) {
                if (t < stream[i].arb_end) {
                    sending[i] = false; /* lost arbitration: become a receiver */
                    nsend--;
                    bus->node[i].arb_lost++;
                } else {
                    bit_error = true; /* sent recessive, read dominant, after arbitration */
                }
            }
        }
    }

    if (bit_error) {
        bus->now_ns += (uint64_t)(bits_played + 14U + 3U) * bus->bit_ns;
        frame_error(bus, sending, CANB_ERR_PROT | CANB_ERR_BUSERROR);
        return true;
    }

    /* The winner's image is what everyone sees. If several senders sent the same
     * image they are all "winners"; use the first one's bits. */
    unsigned winner = 0U;
    while (winner < CAN_BUS_MAX_NODES && !sending[winner]) {
        winner++;
    }
    if (winner >= CAN_BUS_MAX_NODES) {
        return true; /* defensive: cannot happen, nsend > 0 */
    }
    uint8_t wire_bits[CAN_BITS_MAX];
    const size_t n = stream[winner].n;
    memcpy(wire_bits, stream[winner].bits, n);
    if (bus->flip_count > 0U && bus->flip_bit < n) {
        wire_bits[bus->flip_bit] ^= 1U;
        bus->flip_count--;
    }

    /* Every receiver decodes what it heard. */
    can_frame_t heard;
    memset(&heard, 0, sizeof(heard));
    bool any_acker = false;
    bool any_bad = false;
    bool decoded_once = false;
    for (unsigned i = 0; i < CAN_BUS_MAX_NODES; i++) {
        if (!is_receiver(bus, sending, i)) {
            continue;
        }
        can_frame_t f;
        if (can_decode_bits(wire_bits, n, &f, NULL) == CL_OK) {
            if (!decoded_once) {
                heard = f;
                decoded_once = true;
            }
            if (!bus->node[i].listen_only) {
                any_acker = true;
            }
        } else {
            any_bad = true;
        }
    }
    /* A transmitter reads its own frame back, so with no receiver at all it can
     * still tell the frame was fine, but it gets no ACK. */
    bus->now_ns += (uint64_t)(n + 3U) * bus->bit_ns;

    if (any_bad) {
        frame_error(bus, sending, CANB_ERR_PROT | CANB_ERR_BUSERROR);
        return true;
    }
    if (!any_acker) {
        /* ACK error. Error-passive transmitters do not count it, so a lone
         * node stops at passive and never goes bus-off from this alone. */
        for (unsigned i = 0; i < CAN_BUS_MAX_NODES; i++) {
            if (!sending[i]) {
                continue;
            }
            can_node_t *tx = &bus->node[i];
            if (tx->state == CAN_NODE_ACTIVE) {
                tx->tec = (uint16_t)(tx->tec + 8U);
            }
            tx->tx_errors++;
            emit(bus, CAN_EV_ERROR, (int)i, NULL, CANB_ERR_ACK, tx->state);
        }
        for (unsigned i = 0; i < CAN_BUS_MAX_NODES; i++) {
            update_state(bus, (int)i);
        }
        return true;
    }

    /* Success. */
    emit(bus, CAN_EV_FRAME, (int)winner, &heard, 0U, bus->node[winner].state);
    for (unsigned i = 0; i < CAN_BUS_MAX_NODES; i++) {
        can_node_t *nd = &bus->node[i];
        if (sending[i]) {
            nd->tx_ok++;
            tx_pop(nd);
            if (nd->tec > 0U) {
                nd->tec--;
            }
        } else if (is_receiver(bus, sending, i)) {
            nd->rx_ok++;
            rx_push(nd, &heard);
            /* Rule 8: an error-passive receiver drops to 127 (the spec allows
             * 119 to 127), otherwise it counts down by one. */
            if (nd->rec > 127U) {
                nd->rec = 127U;
            } else if (nd->rec > 0U) {
                nd->rec--;
            }
        }
        update_state(bus, (int)i);
    }
    return true;
}

bool can_bus_step(can_bus_t *bus) {
    if (bus == NULL || !play_slot(bus)) {
        return false;
    }
    /* Good or damaged, the slot is over. Counted last, so a node that comes back here
     * did not take part in this frame. */
    recovery_frame_slot(bus);
    return true;
}

uint32_t can_bus_run(can_bus_t *bus, uint32_t max_steps) {
    uint32_t steps = 0U;
    while (steps < max_steps && can_bus_step(bus)) {
        steps++;
    }
    return steps;
}

/* -------------------------------------------------------------- formatting */

size_t can_event_format(const can_event_t *ev, const char *ifname, char *buf, size_t cap) {
    if (ev == NULL || ifname == NULL || buf == NULL || cap == 0U) {
        return 0U;
    }
    const unsigned long long us = ev->t_ns / 1000ULL;
    const unsigned long long sec = us / 1000000ULL;
    const unsigned long long frac = us % 1000000ULL;
    int w;
    if (ev->kind == CAN_EV_STATE) {
        static const char *const names[] = {"error-active", "error-passive", "bus-off"};
        w = snprintf(buf, cap, "# (%llu.%06llu) %s node %d is now %s", sec, frac, ifname, ev->node,
                     names[(unsigned)ev->state % 3U]);
    } else if (ev->kind == CAN_EV_ERROR) {
        w = snprintf(buf, cap, "(%llu.%06llu) %s %08X#0000000000000000", sec, frac, ifname,
                     (unsigned)(CANB_ERR_FLAG | ev->err_class));
    } else {
        const can_frame_t *f = &ev->frame;
        const bool ext = (f->flags & CAN_FLAG_EXT) != 0U;
        const bool fd = (f->flags & CAN_FLAG_FD) != 0U;
        w = snprintf(buf, cap, ext ? "(%llu.%06llu) %s %08X%s" : "(%llu.%06llu) %s %03X%s", sec,
                     frac, ifname, (unsigned)f->id, fd ? "##" : "#");
        size_t pos = (w > 0) ? (size_t)w : cap;
        if (pos < cap && fd) {
            const unsigned fl = ((f->flags & CAN_FLAG_BRS) != 0U ? 1U : 0U) |
                                ((f->flags & CAN_FLAG_ESI) != 0U ? 2U : 0U);
            w = snprintf(&buf[pos], cap - pos, "%X", fl);
            pos += (w > 0) ? (size_t)w : cap;
        }
        if (pos < cap && (f->flags & CAN_FLAG_RTR) != 0U) {
            w = snprintf(&buf[pos], cap - pos, "R");
            pos += (w > 0) ? (size_t)w : cap;
        } else {
            for (uint8_t i = 0; i < f->len && pos < cap; i++) {
                w = snprintf(&buf[pos], cap - pos, "%02X", f->data[i]);
                pos += (w > 0) ? (size_t)w : cap;
            }
        }
        return (pos < cap) ? pos : 0U;
    }
    return (w > 0 && (size_t)w < cap) ? (size_t)w : 0U;
}
