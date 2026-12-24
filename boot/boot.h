/* Firmware update that survives power loss: two image slots and one small record
 * that says which slot to start.
 *
 *   boot_select()          the bootloader calls this at every reset
 *   boot_update_handle()   the bootloader feeds it each ISO-TP message
 *   boot_confirm()         the new firmware calls this once it knows it works
 *
 * Two rules do all the work:
 *   1. Never erase or program the slot or the record that is in use.
 *   2. The switch is one record. It counts only if its CRC is right, so it is
 *      either fully there or not there at all.
 *
 * The CRC finds damage. It is not a signature: anyone can compute it, so this
 * does not stop a person who wants to load their own firmware.
 */
#ifndef CANLITE_BOOT_H
#define CANLITE_BOOT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "canlite/status.h"

/* Flash layout, as offsets from the start of the flash. */
#define BOOT_SECTOR 4096U /* smallest piece that can be erased */
#define BOOT_PAGE 256U    /* most that one program step can write */
#define BOOT_RECORD_ADDR(i) ((uint32_t)(i) * BOOT_SECTOR)
#define BOOT_SLOT_SIZE 0x20000U
#define BOOT_SLOT_ADDR(i) (2U * BOOT_SECTOR + (uint32_t)(i) * BOOT_SLOT_SIZE)
#define BOOT_FLASH_SIZE BOOT_SLOT_ADDR(2U)

/* An image file is this header (20 bytes, little endian) and then the body. */
#define BOOT_IMAGE_MAGIC 0x494D4B4DU /* "MKMI" */
#define BOOT_HEADER_LEN 20U
#define BOOT_BODY_MAX (BOOT_SLOT_SIZE - BOOT_HEADER_LEN)

#define BOOT_NO_SLOT 0xFFU
#define BOOT_TRIES 3U /* starts a new image gets before we go back */

/* The three things flash can do. Each returns CL_OK or an error. */
typedef struct {
    void *ctx;
    cl_status_t (*read)(void *ctx, uint32_t addr, uint8_t *buf, size_t len);
    cl_status_t (*erase)(void *ctx, uint32_t addr); /* one sector, all bytes to 0xFF */
    cl_status_t (*program)(void *ctx, uint32_t addr, const uint8_t *data, size_t len);
} boot_flash_t;

typedef struct {
    uint32_t version;
    uint32_t size; /* bytes in the body */
    uint32_t body_crc;
} boot_header_t;

typedef struct {
    uint32_t seq;   /* the valid record with the highest number counts */
    uint8_t slot;   /* the slot to start */
    uint8_t prev;   /* where to go back to, or BOOT_NO_SLOT */
    bool confirmed; /* false: the image in slot is on trial */
    uint8_t tries;  /* starts left while on trial */
} boot_record_t;

/* CRC-32 as in zip and Ethernet. Start with crc = 0; feed the result back in to go on. */
uint32_t boot_crc32(uint32_t crc, const uint8_t *data, size_t len);
uint32_t boot_get32(const uint8_t *p);
void boot_put32(uint8_t *p, uint32_t v);

/* Take the header apart. CL_ERR_FORM, CL_ERR_CRC or CL_ERR_RANGE (size) if it is not good. */
cl_status_t boot_header_parse(const uint8_t raw[BOOT_HEADER_LEN], boot_header_t *h);
/* Read a slot back from flash and check header and body. */
cl_status_t boot_image_check(const boot_flash_t *f, uint8_t slot, boot_header_t *h);

/* The newest valid record. CL_ERR_STATE if there is none. */
cl_status_t boot_record_load(const boot_flash_t *f, boot_record_t *r);
/* Replace the record. r->seq is filled in. */
cl_status_t boot_record_store(const boot_flash_t *f, boot_record_t *r);

/* Which slot to start? Counts down the tries of an image on trial and goes back to
 * the old one when they are used up. If the record cannot be written, it starts the old one and
 * the record still names the other. An error means: start nothing, wait for an update. */
cl_status_t boot_select(const boot_flash_t *f, uint8_t *slot);
/* The image in slot `running` works: keep it. Safe to call again. Does nothing if another image is
 * the one on trial: the old image must not confirm the new one. */
cl_status_t boot_confirm(const boot_flash_t *f, uint8_t running);

/* --- the update protocol -------------------------------------------------
 * Requests and answers are shaped like UDS (ISO 14229) and use its numbers, but
 * this is not a UDS implementation: no sessions, no security access.
 *
 *   22 F1 89          read version    -> 62 F1 89 version(4) slot confirmed
 *   34 header(20)     start           -> 74 20 maxblock(2)     erases the free slot
 *   36 n data(1-256)  one page        -> 76 n                  n = 1, 2 ... 255, 0, 1
 *   37                check and switch-> 77
 *   11 01             reset           -> 51 01
 * A refusal is 7F, the request's number, and one of the codes below. */
#define BOOT_NRC_LENGTH 0x13U      /* message has the wrong length */
#define BOOT_NRC_CONDITIONS 0x22U  /* not now: version not newer, or an image is on trial */
#define BOOT_NRC_SEQUENCE 0x24U    /* not expected at this point */
#define BOOT_NRC_RANGE 0x31U       /* bad header or size */
#define BOOT_NRC_PROGRAMMING 0x72U /* flash failed, or the finished image is not right */
#define BOOT_NRC_BLOCK 0x73U       /* wrong block number */
#define BOOT_NRC_UNKNOWN 0x11U

#define BOOT_REQUEST_MAX (2U + BOOT_PAGE)
#define BOOT_RESPONSE_MAX 9U

typedef struct {
    const boot_flash_t *flash;
    bool receiving;
    bool finished;      /* the switch is made: say yes again if the tester asks again */
    uint8_t slot;       /* where the new image goes */
    uint8_t next_block; /* number we expect next */
    uint32_t total;     /* bytes announced: header and body */
    uint32_t received;
    uint8_t header[BOOT_HEADER_LEN]; /* as announced; must match what is in flash at the end */
    bool reset_wanted;
} boot_update_t;

void boot_update_init(boot_update_t *u, const boot_flash_t *flash);
/* One request in, one answer out. Returns the length of the answer. */
size_t boot_update_handle(boot_update_t *u, const uint8_t *req, size_t len,
                          uint8_t resp[BOOT_RESPONSE_MAX]);

#endif
