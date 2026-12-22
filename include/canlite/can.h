/* CAN 2.0 and CAN-FD style frames: the frame type, DLC table, CRC, and a
 * bit-level encoder and decoder (bit stuffing included).
 *
 * "FD style" means: 64-byte payloads, the FD DLC table, the BRS and ESI flags
 * and the 17 and 21 bit CRCs. It is NOT bit-exact with ISO 11898-1:2015: there is
 * no stuff-count field, and the CRC field uses normal dynamic stuffing. See
 * docs/LIMITS.md.
 *
 * Bit values on the wire: 0 = dominant, 1 = recessive. One bit per byte.
 */
#ifndef CANLITE_CAN_H
#define CANLITE_CAN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "canlite/status.h"

#define CAN_MAX_DATA_CLASSIC 8U
#define CAN_MAX_DATA_FD 64U
#define CAN_ID_STD_MASK 0x7FFU
#define CAN_ID_EXT_MASK 0x1FFFFFFFU

/* Worst case: 29-bit id, 64 data bytes, 21-bit CRC, all stuffed, plus the
 * 10 fixed tail bits comes to 727 bits. 800 leaves room. */
#define CAN_BITS_MAX 800U
/* Number of fixed-form bits after the CRC: CRC delimiter, ACK slot, ACK
 * delimiter, 7 bits of end-of-frame. */
#define CAN_TAIL_BITS 10U

#define CAN_FLAG_EXT 0x01U /* 29-bit identifier */
#define CAN_FLAG_RTR 0x02U /* remote frame (classic only) */
#define CAN_FLAG_FD 0x04U  /* FD-style frame */
#define CAN_FLAG_BRS 0x08U /* bit rate switch (FD only) */
#define CAN_FLAG_ESI 0x10U /* error state indicator (FD only) */

typedef struct {
    uint32_t id;       /* 11 or 29 bits, see CAN_FLAG_EXT */
    uint8_t flags;     /* CAN_FLAG_* */
    uint8_t len;       /* data bytes (for a classic remote frame: the requested length) */
    uint8_t data[CAN_MAX_DATA_FD];
} can_frame_t;

/* The wire image of one frame. */
typedef struct {
    uint8_t bits[CAN_BITS_MAX];
    size_t n;       /* number of bits used */
    size_t arb_end; /* index of the first bit after the arbitration field */
} can_bits_t;

/* DLC code (0..15) to data length. Classic frames cap at 8. */
uint8_t can_dlc_to_len(uint8_t dlc, bool fd);
/* Data length to DLC code. FD lengths above 8 must be exactly 12,16,20,24,32,48,64. */
cl_status_t can_len_to_dlc(uint8_t len, bool fd, uint8_t *dlc);
/* Smallest valid FD length that is >= len. CL_ERR_RANGE if len > 64. */
cl_status_t can_fd_round_up(uint8_t len, uint8_t *out);

/* CRC over a bit array. width is 15 (classic, start value 0), 17 or 21 (FD style,
 * start value 1 in the top bit). Any other width returns 0. */
uint32_t can_crc(const uint8_t *bits, size_t n, unsigned width);
/* Same, with an explicit start value (used by the tests to match published check values). */
uint32_t can_crc_init(const uint8_t *bits, size_t n, unsigned width, uint32_t init);

/* CL_OK if the frame is allowed, else CL_ERR_RANGE or CL_ERR_ARG. */
cl_status_t can_frame_validate(const can_frame_t *f);
/* true if both frames carry the same id, flags, length and data bytes. */
bool can_frame_equal(const can_frame_t *a, const can_frame_t *b);

/* Build the wire image. ack = true puts a dominant bit in the ACK slot, as a
 * receiver would. */
cl_status_t can_encode_bits(const can_frame_t *f, bool ack, can_bits_t *out);

/* Parse a wire image. nbits must be the exact frame length (SOF to the last
 * EOF bit). On success *acked tells whether the ACK slot was dominant. acked
 * may be NULL. On failure *out is not touched. Errors: CL_ERR_ARG, CL_ERR_TRUNC,
 * CL_ERR_STUFF, CL_ERR_FORM, CL_ERR_CRC. */
cl_status_t can_decode_bits(const uint8_t *bits, size_t nbits, can_frame_t *out, bool *acked);

#endif
