#include "fuzz_decode.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "canlite/can.h"

/* If the decoder accepts these bits, encoding the result must reproduce them. */
static void check_canonical(const uint8_t *bits, size_t n) {
    can_frame_t f;
    bool acked = false;
    if (can_decode_bits(bits, n, &f, &acked) != CL_OK) {
        return;
    }
    if (can_frame_validate(&f) != CL_OK) {
        abort(); /* the decoder produced a frame the encoder would refuse */
    }
    can_bits_t again;
    if (can_encode_bits(&f, acked, &again) != CL_OK) {
        abort();
    }
    if (again.n != n || memcmp(again.bits, bits, n) != 0) {
        abort(); /* accepted bits that are not the canonical encoding of their frame */
    }
}

static void run_raw(const uint8_t *data, size_t size) {
    uint8_t bits[CAN_BITS_MAX] = {0};
    size_t n = (size < CAN_BITS_MAX) ? size : CAN_BITS_MAX;
    for (size_t i = 0; i < n; i++) {
        bits[i] = data[i] & 1U;
    }
    check_canonical(bits, n);
}

static void run_structured(const uint8_t *data, size_t size) {
    if (size < 8U) {
        return;
    }
    can_frame_t f;
    memset(&f, 0, sizeof(f));
    const uint8_t flags_in = data[1];
    f.flags = 0U;
    f.flags |= ((flags_in & 1U) != 0U) ? CAN_FLAG_EXT : 0U;
    const bool fd = ((flags_in & 4U) != 0U);
    if (fd) {
        f.flags |= CAN_FLAG_FD;
        f.flags |= ((flags_in & 8U) != 0U) ? CAN_FLAG_BRS : 0U;
        f.flags |= ((flags_in & 16U) != 0U) ? CAN_FLAG_ESI : 0U;
    } else {
        f.flags |= ((flags_in & 2U) != 0U) ? CAN_FLAG_RTR : 0U;
    }
    uint32_t id = (uint32_t)data[2] | ((uint32_t)data[3] << 8U) | ((uint32_t)data[4] << 16U) |
                  ((uint32_t)data[5] << 24U);
    id &= ((f.flags & CAN_FLAG_EXT) != 0U) ? CAN_ID_EXT_MASK : CAN_ID_STD_MASK;
    f.id = id;
    f.len = can_dlc_to_len(data[6] & 0x0FU, fd);
    size_t pos = 7U;
    if ((f.flags & CAN_FLAG_RTR) == 0U) {
        for (uint8_t i = 0; i < f.len; i++) {
            f.data[i] = (pos < size) ? data[pos] : 0U;
            pos++;
        }
    }
    can_bits_t w;
    if (can_encode_bits(&f, false, &w) != CL_OK) {
        abort(); /* a frame built to be valid must encode */
    }
    can_frame_t back;
    bool acked = true;
    if (can_decode_bits(w.bits, w.n, &back, &acked) != CL_OK || acked ||
        !can_frame_equal(&f, &back)) {
        abort();
    }
    /* flip bits at the positions in the rest of the input, two bytes each */
    for (; pos + 1U < size; pos += 2U) {
        const size_t at = ((size_t)data[pos] | ((size_t)data[pos + 1U] << 8U)) % w.n;
        w.bits[at] ^= 1U;
    }
    check_canonical(w.bits, w.n);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (size == 0U) {
        return 0;
    }
    if ((data[0] & 0x80U) != 0U) {
        run_structured(data, size);
    } else {
        run_raw(data, size);
    }
    return 0;
}
