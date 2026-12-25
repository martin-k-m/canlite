#include "canlite/isotp.h"

#include <string.h>

#define PCI_SF 0x0U
#define PCI_FF 0x1U
#define PCI_CF 0x2U
#define PCI_FC 0x3U

#define FC_CTS 0U
#define FC_WAIT 1U
#define FC_OVFLW 2U

#define DEFAULT_TIMEOUT_MS 1000U
#define DEFAULT_MAX_WAIT 10U

static bool time_after(uint32_t now, uint32_t deadline) {
    return (int32_t)(now - deadline) > 0;
}

static bool valid_frame_len(uint8_t n) {
    return n == 8U || n == 12U || n == 16U || n == 20U || n == 24U || n == 32U || n == 48U ||
           n == 64U;
}

/* STmin byte to milliseconds. 0xF1..0xF9 are 100..900 microseconds: round up to
 * 1 ms. Anything else that is reserved counts as the maximum, 127 ms. */
static uint32_t stmin_to_ms(uint8_t s) {
    if (s <= 0x7FU) {
        return s;
    }
    if (s >= 0xF1U && s <= 0xF9U) {
        return 1U;
    }
    return 127U;
}

/* Most payload bytes a single frame can carry. */
static size_t sf_capacity(const isotp_cfg_t *c) {
    return (c->frame_len > 8U) ? (size_t)c->frame_len - 2U : (size_t)c->frame_len - 1U;
}

/* Start a frame to send: ids and flags are set, data bytes are padded and the
 * length is rounded up to a valid CAN length. */
static void finish_frame(const isotp_cfg_t *c, can_frame_t *out, size_t used) {
    size_t total;
    if (c->frame_len > 8U) {
        uint8_t up = 0U;
        (void)can_fd_round_up((uint8_t)used, &up);
        total = up;
    } else {
        total = c->frame_len;
    }
    if (total > c->frame_len) {
        total = c->frame_len;
    }
    for (size_t i = used; i < total; i++) {
        out->data[i] = c->pad_byte;
    }
    out->len = (uint8_t)total;
}

static void start_frame(const isotp_cfg_t *c, can_frame_t *out) {
    memset(out, 0, sizeof(*out));
    out->id = c->tx_id;
    out->flags =
        (uint8_t)((c->extended_ids ? CAN_FLAG_EXT : 0U) | ((c->frame_len > 8U) ? CAN_FLAG_FD : 0U));
}

/* ----------------------------------------------------------------- setup */

cl_status_t isotp_init(isotp_t *it, const isotp_cfg_t *cfg, uint8_t *rx_buf, size_t rx_cap) {
    if (it == NULL || cfg == NULL || rx_buf == NULL) {
        return CL_ERR_ARG;
    }
    if (!valid_frame_len(cfg->frame_len) || rx_cap == 0U || cfg->stmin > 0x7FU) {
        return CL_ERR_RANGE;
    }
    const uint32_t id_max = cfg->extended_ids ? CAN_ID_EXT_MASK : CAN_ID_STD_MASK;
    if (cfg->tx_id > id_max || cfg->rx_id > id_max) {
        return CL_ERR_RANGE;
    }
    memset(it, 0, sizeof(*it));
    it->cfg = *cfg;
    if (it->cfg.timeout_ms == 0U) {
        it->cfg.timeout_ms = DEFAULT_TIMEOUT_MS;
    }
    if (it->cfg.max_wait == 0U) {
        it->cfg.max_wait = DEFAULT_MAX_WAIT;
    }
    it->rx_buf = rx_buf;
    it->rx_cap = (rx_cap > ISOTP_MAX_MESSAGE) ? ISOTP_MAX_MESSAGE : rx_cap;
    it->tx_result = CL_OK;
    return CL_OK;
}

cl_status_t isotp_send(isotp_t *it, const uint8_t *data, size_t len, uint32_t now_ms) {
    (void)now_ms;
    if (it == NULL || data == NULL) {
        return CL_ERR_ARG;
    }
    if (len == 0U || len > ISOTP_MAX_MESSAGE) {
        return CL_ERR_RANGE;
    }
    if (it->tx_state != ISOTP_TX_IDLE) {
        return CL_ERR_BUSY;
    }
    it->tx_data = data;
    it->tx_len = len;
    it->tx_pos = 0U;
    it->tx_sn = 1U;
    it->tx_waits = 0U;
    it->tx_result = CL_OK;
    it->tx_state = ISOTP_TX_SEND_FIRST;
    return CL_OK;
}

void isotp_tx_sent(isotp_t *it) {
    if (it != NULL && it->tx_state == ISOTP_TX_WAIT_SENT) {
        it->tx_state = ISOTP_TX_IDLE;
    }
}

void isotp_tx_fail(isotp_t *it, cl_status_t why) {
    if (it != NULL) {
        it->tx_state = ISOTP_TX_IDLE;
        it->tx_result = why;
    }
}

isotp_tx_state_t isotp_tx_state(const isotp_t *it) {
    return it->tx_state;
}

cl_status_t isotp_tx_result(const isotp_t *it) {
    return (it->tx_state == ISOTP_TX_IDLE) ? it->tx_result : CL_AGAIN;
}

isotp_rx_state_t isotp_rx_state(const isotp_t *it) {
    return it->rx_state;
}

cl_status_t isotp_rx_take(const isotp_t *it, const uint8_t **data, size_t *len) {
    if (it == NULL || data == NULL || len == NULL) {
        return CL_ERR_ARG;
    }
    if (it->rx_state != ISOTP_RX_READY) {
        return CL_AGAIN;
    }
    *data = it->rx_buf;
    *len = it->rx_len;
    return CL_OK;
}

void isotp_rx_release(isotp_t *it) {
    if (it != NULL && it->rx_state == ISOTP_RX_READY) {
        it->rx_state = ISOTP_RX_IDLE;
    }
}

cl_status_t isotp_rx_error(isotp_t *it) {
    cl_status_t e = it->rx_error;
    it->rx_error = CL_OK;
    return e;
}

static void tx_abort(isotp_t *it, cl_status_t why) {
    it->tx_state = ISOTP_TX_IDLE;
    it->tx_result = why;
}

static void rx_abort(isotp_t *it, cl_status_t why) {
    it->rx_state = ISOTP_RX_IDLE;
    it->rx_error = why;
}

void isotp_rx_fail(isotp_t *it, cl_status_t why) {
    if (it != NULL && it->rx_state == ISOTP_RX_WAIT_CF) {
        rx_abort(it, why);
    }
}

/* ------------------------------------------------------------- receiving */

static void on_single_frame(isotp_t *it, const can_frame_t *f) {
    /* Short frames (8 bytes or less) carry the length in the low nibble of byte 0.
     * Longer FD frames use the escape: nibble 0, length in byte 1. */
    size_t n = f->data[0] & 0x0FU;
    size_t off = 1U;
    if (f->len > 8U) {
        if (n != 0U) {
            it->rx_ignored++;
            return;
        }
        n = f->data[1];
        off = 2U;
    }
    if (n == 0U || off + n > f->len || (f->len <= 8U && n > 7U)) {
        it->rx_ignored++;
        return;
    }
    if (it->rx_state == ISOTP_RX_READY) {
        it->rx_dropped++; /* the user has not taken the last message */
        return;
    }
    if (n > it->rx_cap) {
        rx_abort(it, CL_ERR_OVERFLOW); /* also ends a half-received message */
        return;
    }
    memcpy(it->rx_buf, &f->data[off], n);
    it->rx_len = n;
    it->rx_state = ISOTP_RX_READY; /* a new SF also ends any half-received message */
}

static void on_first_frame(isotp_t *it, const can_frame_t *f, uint32_t now_ms) {
    if (f->len < 8U) {
        it->rx_ignored++;
        return;
    }
    const size_t total = ((size_t)(f->data[0] & 0x0FU) << 8U) | f->data[1];
    const size_t first = (size_t)f->len - 2U;
    const size_t single = (f->len > 8U) ? first : 7U; /* most that a single frame can carry */
    if (total <= single) {
        it->rx_ignored++; /* 0 means the 32-bit escape, which is not supported; and a message this
                             short would be an SF */
        return;
    }
    if (it->rx_state == ISOTP_RX_READY || total > it->rx_cap) {
        if (it->rx_state == ISOTP_RX_READY) {
            it->rx_dropped++;
        } else if (it->rx_state == ISOTP_RX_WAIT_CF) {
            /* The sender gave up the old message. Its frames must not mix with the new ones. */
            rx_abort(it, CL_ERR_OVERFLOW);
        }
        it->fc_pending = true;
        it->fc_status = FC_OVFLW;
        return;
    }
    memcpy(it->rx_buf, &f->data[2], first);
    it->rx_len = total;
    it->rx_pos = first;
    it->rx_sn = 1U;
    it->rx_dl = f->len;
    it->rx_block_count = 0U;
    it->rx_state = ISOTP_RX_WAIT_CF;
    it->rx_deadline_ms = now_ms + it->cfg.timeout_ms;
    it->fc_pending = true;
    it->fc_status = FC_CTS;
}

static void on_consecutive_frame(isotp_t *it, const can_frame_t *f, uint32_t now_ms) {
    if (it->rx_state != ISOTP_RX_WAIT_CF) {
        it->rx_ignored++;
        return;
    }
    if ((f->data[0] & 0x0FU) != it->rx_sn) {
        rx_abort(it, CL_ERR_SEQ);
        return;
    }
    const size_t remaining = it->rx_len - it->rx_pos;
    const size_t room = (size_t)it->rx_dl - 1U; /* bytes a full CF carries */
    size_t take = (remaining < room) ? remaining : room;
    if ((size_t)f->len < 1U + take) {
        rx_abort(it, CL_ERR_FORM); /* short frame before the end of the message */
        return;
    }
    memcpy(&it->rx_buf[it->rx_pos], &f->data[1], take);
    it->rx_pos += take;
    it->rx_sn = (uint8_t)((it->rx_sn + 1U) & 0x0FU);
    if (it->rx_pos >= it->rx_len) {
        it->rx_state = ISOTP_RX_READY;
        return;
    }
    it->rx_deadline_ms = now_ms + it->cfg.timeout_ms;
    if (it->cfg.block_size != 0U) {
        it->rx_block_count++;
        if (it->rx_block_count >= it->cfg.block_size) {
            it->rx_block_count = 0U;
            it->fc_pending = true;
            it->fc_status = FC_CTS;
        }
    }
}

/* ------------------------------------------------------- flow control in */

static void on_flow_control(isotp_t *it, const can_frame_t *f, uint32_t now_ms) {
    if (it->tx_state != ISOTP_TX_WAIT_FC || f->len < 3U) {
        it->rx_ignored++;
        return;
    }
    switch (f->data[0] & 0x0FU) {
    case FC_CTS:
        it->tx_bs = f->data[1];
        it->tx_block_left = f->data[1];
        it->tx_stmin_ms = stmin_to_ms(f->data[2]);
        it->tx_waits = 0U;
        it->tx_next_ms = now_ms; /* first CF of a block may go at once */
        it->tx_state = ISOTP_TX_SEND_CF;
        break;
    case FC_WAIT:
        it->tx_waits++;
        if (it->tx_waits > it->cfg.max_wait) {
            tx_abort(it, CL_ERR_BUSY);
        } else {
            it->tx_deadline_ms = now_ms + it->cfg.timeout_ms;
        }
        break;
    case FC_OVFLW:
        tx_abort(it, CL_ERR_OVERFLOW);
        break;
    default:
        tx_abort(it, CL_ERR_FORM);
        break;
    }
}

cl_status_t isotp_on_frame(isotp_t *it, const can_frame_t *f, uint32_t now_ms) {
    if (it == NULL || f == NULL) {
        return CL_ERR_ARG;
    }
    const bool ext = (f->flags & CAN_FLAG_EXT) != 0U;
    if (f->id != it->cfg.rx_id || ext != it->cfg.extended_ids) {
        return CL_AGAIN;
    }
    /* A length over 64 cannot come from a bus, and copying by it would read past f->data. */
    if ((f->flags & CAN_FLAG_RTR) != 0U || f->len == 0U || f->len > CAN_MAX_DATA_FD) {
        it->rx_ignored++;
        return CL_OK;
    }
    switch ((unsigned)(f->data[0] >> 4U)) {
    case PCI_SF:
        on_single_frame(it, f);
        break;
    case PCI_FF:
        on_first_frame(it, f, now_ms);
        break;
    case PCI_CF:
        on_consecutive_frame(it, f, now_ms);
        break;
    case PCI_FC:
        on_flow_control(it, f, now_ms);
        break;
    default:
        it->rx_ignored++;
        break;
    }
    return CL_OK;
}

/* --------------------------------------------------------------- sending */

/* The last frame was handed out. */
static void tx_all_out(isotp_t *it) {
    it->tx_state = it->tx_confirm ? ISOTP_TX_WAIT_SENT : ISOTP_TX_IDLE;
    it->tx_result = CL_OK;
}

static void build_first(isotp_t *it, can_frame_t *out, uint32_t now_ms) {
    const isotp_cfg_t *c = &it->cfg;
    start_frame(c, out);
    if (it->tx_len <= sf_capacity(c)) {
        size_t used;
        if (it->tx_len <= 7U) {
            out->data[0] = (uint8_t)it->tx_len; /* short form, fits an 8-byte frame */
            used = 1U;
        } else {
            out->data[0] = 0x00U; /* escape form for frames longer than 8 bytes */
            out->data[1] = (uint8_t)it->tx_len;
            used = 2U;
        }
        memcpy(&out->data[used], it->tx_data, it->tx_len);
        finish_frame(c, out, used + it->tx_len);
        it->tx_pos = it->tx_len;
        tx_all_out(it);
        return;
    }
    const size_t first = (size_t)c->frame_len - 2U;
    out->data[0] = (uint8_t)((PCI_FF << 4U) | ((it->tx_len >> 8U) & 0x0FU));
    out->data[1] = (uint8_t)(it->tx_len & 0xFFU);
    memcpy(&out->data[2], it->tx_data, first);
    finish_frame(c, out, 2U + first);
    it->tx_pos = first;
    it->tx_state = ISOTP_TX_WAIT_FC;
    it->tx_deadline_ms = now_ms + c->timeout_ms;
}

static void build_consecutive(isotp_t *it, can_frame_t *out, uint32_t now_ms) {
    const isotp_cfg_t *c = &it->cfg;
    start_frame(c, out);
    const size_t room = (size_t)c->frame_len - 1U;
    const size_t remaining = it->tx_len - it->tx_pos;
    const size_t take = (remaining < room) ? remaining : room;
    out->data[0] = (uint8_t)((PCI_CF << 4U) | (it->tx_sn & 0x0FU));
    memcpy(&out->data[1], &it->tx_data[it->tx_pos], take);
    finish_frame(c, out, 1U + take);
    it->tx_pos += take;
    it->tx_sn = (uint8_t)((it->tx_sn + 1U) & 0x0FU);
    if (it->tx_pos >= it->tx_len) {
        tx_all_out(it);
        return;
    }
    if (it->tx_bs != 0U) {
        it->tx_block_left--;
        if (it->tx_block_left == 0U) {
            it->tx_state = ISOTP_TX_WAIT_FC;
            it->tx_deadline_ms = now_ms + c->timeout_ms;
            return;
        }
    }
    /* This frame may go out at the very end of the tick now_ms, so one more tick has to pass. */
    it->tx_next_ms = now_ms + ((it->tx_stmin_ms == 0U) ? 0U : it->tx_stmin_ms + 1U);
}

bool isotp_fc_due(isotp_t *it, uint32_t now_ms) {
    if (it->rx_state == ISOTP_RX_WAIT_CF && time_after(now_ms, it->rx_deadline_ms)) {
        rx_abort(it, CL_ERR_TIMEOUT);
    }
    /* No "go on" for a reception that has ended: the sender would send to nobody. */
    if (it->fc_status == FC_CTS && it->rx_state != ISOTP_RX_WAIT_CF) {
        it->fc_pending = false;
    }
    return it->fc_pending;
}

cl_status_t isotp_poll(isotp_t *it, uint32_t now_ms, can_frame_t *out) {
    if (it == NULL || out == NULL) {
        return CL_ERR_ARG;
    }
    /* timeouts first */
    if (it->tx_state == ISOTP_TX_WAIT_FC && time_after(now_ms, it->tx_deadline_ms)) {
        tx_abort(it, CL_ERR_TIMEOUT);
    }
    /* a pending flow control goes before anything else */
    if (isotp_fc_due(it, now_ms)) {
        const isotp_cfg_t *c = &it->cfg;
        start_frame(c, out);
        out->data[0] = (uint8_t)((PCI_FC << 4U) | it->fc_status);
        out->data[1] = c->block_size;
        out->data[2] = c->stmin;
        finish_frame(c, out, 3U);
        it->fc_pending = false;
        return CL_OK;
    }
    switch (it->tx_state) {
    case ISOTP_TX_SEND_FIRST:
        build_first(it, out, now_ms);
        return CL_OK;
    case ISOTP_TX_SEND_CF:
        if (time_after(it->tx_next_ms, now_ms)) {
            return CL_AGAIN; /* STmin has not passed yet */
        }
        build_consecutive(it, out, now_ms);
        return CL_OK;
    case ISOTP_TX_IDLE:
    case ISOTP_TX_WAIT_FC:
    case ISOTP_TX_WAIT_SENT:
    default:
        return CL_AGAIN;
    }
}
