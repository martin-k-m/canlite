/* The update protocol: one request in, one answer out. The transport (ISO-TP on
 * CAN) is not known here. */
#include "boot.h"

#include <string.h>

#define SID_RESET 0x11U
#define SID_READ_ID 0x22U
#define SID_START 0x34U
#define SID_DATA 0x36U
#define SID_FINISH 0x37U
#define POSITIVE 0x40U /* a good answer is the request's number plus this */

void boot_update_init(boot_update_t *u, const boot_flash_t *flash) {
    memset(u, 0, sizeof(*u));
    u->flash = flash;
}

/* Every handler returns 0 for "yes" or a refusal code. */

static uint8_t on_start(boot_update_t *u, const uint8_t *req, size_t len) {
    u->receiving = false;
    u->finished = false;
    if (len != 1U + BOOT_HEADER_LEN) {
        return BOOT_NRC_LENGTH;
    }
    boot_header_t h;
    if (boot_header_parse(&req[1], &h) != CL_OK) {
        return BOOT_NRC_RANGE;
    }

    boot_record_t r;
    boot_header_t running;
    uint8_t slot = 0U;
    if (boot_record_load(u->flash, &r) == CL_OK) {
        if (r.confirmed) {
            slot = (r.slot == 0U) ? 1U : 0U;
            if (boot_image_check(u->flash, r.slot, &running) == CL_OK &&
                h.version <= running.version) {
                return BOOT_NRC_CONDITIONS; /* old or same version, or a replayed update */
            }
        } else if (r.prev != BOOT_NO_SLOT ||
                   (r.tries > 0U && boot_image_check(u->flash, r.slot, &running) == CL_OK)) {
            /* An image is on trial. With an old image, the other slot is the one to go back to:
             * keep it. A first image has none, and it is in the slot we would erase: keep it
             * while it can still be started. */
            return BOOT_NRC_CONDITIONS;
        }
    }

    const uint32_t total = BOOT_HEADER_LEN + h.size;
    for (uint32_t off = 0U; off < total; off += BOOT_SECTOR) {
        if (u->flash->erase(u->flash->ctx, BOOT_SLOT_ADDR(slot) + off) != CL_OK) {
            return BOOT_NRC_PROGRAMMING;
        }
    }
    memcpy(u->header, &req[1], BOOT_HEADER_LEN);
    u->slot = slot;
    u->total = total;
    u->received = 0U;
    u->next_block = 1U;
    u->receiving = true;
    return 0U;
}

static uint8_t on_data(boot_update_t *u, const uint8_t *req, size_t len) {
    if (!u->receiving) {
        return BOOT_NRC_SEQUENCE;
    }
    if (len < 3U) {
        return BOOT_NRC_LENGTH;
    }
    if (u->received > 0U && req[1] == (uint8_t)(u->next_block - 1U)) {
        return 0U; /* sent again because our answer was lost: it is in flash already */
    }
    if (req[1] != u->next_block) {
        return BOOT_NRC_BLOCK;
    }
    const uint32_t left = u->total - u->received;
    const uint32_t want = (left < BOOT_PAGE) ? left : BOOT_PAGE;
    if (want == 0U) {
        return BOOT_NRC_SEQUENCE;
    }
    if (len - 2U != want) {
        return BOOT_NRC_LENGTH;
    }
    if (u->flash->program(u->flash->ctx, BOOT_SLOT_ADDR(u->slot) + u->received, &req[2], want) !=
        CL_OK) {
        u->receiving = false;
        return BOOT_NRC_PROGRAMMING;
    }
    u->received += want;
    u->next_block++;
    return 0U;
}

static uint8_t on_finish(boot_update_t *u, size_t len) {
    if (len != 1U) {
        return BOOT_NRC_LENGTH;
    }
    if (u->finished) {
        return 0U; /* sent again because our answer was lost: the switch is made already */
    }
    if (!u->receiving || u->received != u->total) {
        u->receiving = false;
        return BOOT_NRC_SEQUENCE; /* cut short */
    }
    u->receiving = false;

    /* Read it all back from flash. What counts is what is stored, not what was sent. */
    boot_header_t h;
    uint8_t stored[BOOT_HEADER_LEN];
    if (boot_image_check(u->flash, u->slot, &h) != CL_OK ||
        u->flash->read(u->flash->ctx, BOOT_SLOT_ADDR(u->slot), stored, sizeof(stored)) != CL_OK ||
        memcmp(stored, u->header, sizeof(stored)) != 0) {
        return BOOT_NRC_PROGRAMMING;
    }

    /* Only now: the switch. */
    boot_record_t r;
    const bool installed = boot_record_load(u->flash, &r) == CL_OK && r.confirmed;
    r.prev = installed ? r.slot : BOOT_NO_SLOT;
    r.slot = u->slot;
    r.confirmed = false;
    r.tries = BOOT_TRIES;
    u->finished = boot_record_store(u->flash, &r) == CL_OK;
    return u->finished ? 0U : BOOT_NRC_PROGRAMMING;
}

static size_t read_version(const boot_update_t *u, uint8_t resp[BOOT_RESPONSE_MAX]) {
    boot_record_t r;
    boot_header_t h = {0};
    uint8_t slot = BOOT_NO_SLOT;
    bool confirmed = false;
    if (boot_record_load(u->flash, &r) == CL_OK &&
        boot_image_check(u->flash, r.slot, &h) == CL_OK) {
        slot = r.slot;
        confirmed = r.confirmed;
    } else {
        h.version = 0U;
    }
    resp[0] = SID_READ_ID + POSITIVE;
    resp[1] = 0xF1U;
    resp[2] = 0x89U;
    boot_put32(&resp[3], h.version);
    resp[7] = slot;
    resp[8] = confirmed ? 1U : 0U;
    return 9U;
}

size_t boot_update_handle(boot_update_t *u, const uint8_t *req, size_t len,
                          uint8_t resp[BOOT_RESPONSE_MAX]) {
    if (len == 0U) {
        return 0U;
    }
    uint8_t refusal = BOOT_NRC_UNKNOWN;
    size_t n = 1U;
    resp[0] = (uint8_t)(req[0] + POSITIVE);
    switch (req[0]) {
    case SID_READ_ID:
        if (len == 3U && req[1] == 0xF1U && req[2] == 0x89U) {
            return read_version(u, resp);
        }
        refusal = BOOT_NRC_RANGE;
        break;
    case SID_START:
        refusal = on_start(u, req, len);
        resp[1] = 0x20U; /* the next field is two bytes long */
        resp[2] = (uint8_t)(BOOT_REQUEST_MAX >> 8U);
        resp[3] = (uint8_t)(BOOT_REQUEST_MAX & 0xFFU);
        n = 4U;
        break;
    case SID_DATA:
        refusal = on_data(u, req, len);
        resp[1] = (len > 1U) ? req[1] : 0U;
        n = 2U;
        break;
    case SID_FINISH:
        refusal = on_finish(u, len);
        break;
    case SID_RESET:
        refusal = (len == 2U && req[1] == 1U) ? 0U : BOOT_NRC_RANGE;
        u->reset_wanted = (refusal == 0U);
        resp[1] = 1U;
        n = 2U;
        break;
    default:
        break;
    }
    if (refusal != 0U) {
        resp[0] = 0x7FU;
        resp[1] = req[0];
        resp[2] = refusal;
        n = 3U;
    }
    return n;
}
