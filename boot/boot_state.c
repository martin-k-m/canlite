/* What is in flash, and which slot to start. */
#include "boot.h"

#include <string.h>

#define RECORD_MAGIC 0x52434442U /* "BDCR" */
#define RECORD_LEN 16U

uint32_t boot_get32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8U) | ((uint32_t)p[2] << 16U) |
           ((uint32_t)p[3] << 24U);
}

void boot_put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8U);
    p[2] = (uint8_t)(v >> 16U);
    p[3] = (uint8_t)(v >> 24U);
}

uint32_t boot_crc32(uint32_t crc, const uint8_t *data, size_t len) {
    crc = ~crc;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (unsigned bit = 0; bit < 8U; bit++) {
            crc = (crc >> 1U) ^ ((crc & 1U) != 0U ? 0xEDB88320U : 0U);
        }
    }
    return ~crc;
}

/* ---------------------------------------------------------------- images */

/* Header: magic, version, body size, CRC of the body, CRC of these 16 bytes. */
cl_status_t boot_header_parse(const uint8_t raw[BOOT_HEADER_LEN], boot_header_t *h) {
    if (boot_get32(&raw[0]) != BOOT_IMAGE_MAGIC) {
        return CL_ERR_FORM;
    }
    if (boot_crc32(0U, raw, 16U) != boot_get32(&raw[16])) {
        return CL_ERR_CRC;
    }
    h->version = boot_get32(&raw[4]);
    h->size = boot_get32(&raw[8]);
    h->body_crc = boot_get32(&raw[12]);
    return (h->size > 0U && h->size <= BOOT_BODY_MAX) ? CL_OK : CL_ERR_RANGE;
}

cl_status_t boot_image_check(const boot_flash_t *f, uint8_t slot, boot_header_t *h) {
    uint8_t buf[64];
    if (slot > 1U) {
        return CL_ERR_ARG;
    }
    uint32_t addr = BOOT_SLOT_ADDR(slot);
    cl_status_t st = f->read(f->ctx, addr, buf, BOOT_HEADER_LEN);
    if (st == CL_OK) {
        st = boot_header_parse(buf, h);
    }
    if (st != CL_OK) {
        return st;
    }
    addr += BOOT_HEADER_LEN;
    uint32_t crc = 0U;
    for (uint32_t left = h->size; left > 0U;) {
        const uint32_t n = (left < sizeof(buf)) ? left : (uint32_t)sizeof(buf);
        st = f->read(f->ctx, addr, buf, n);
        if (st != CL_OK) {
            return st;
        }
        crc = boot_crc32(crc, buf, n);
        addr += n;
        left -= n;
    }
    return (crc == h->body_crc) ? CL_OK : CL_ERR_CRC;
}

/* ------------------------------------------------------------ the record */

/* Record: magic, seq, slot, prev, confirmed, tries, CRC of these 12 bytes. */
static cl_status_t record_read(const boot_flash_t *f, unsigned sector, boot_record_t *r) {
    uint8_t raw[RECORD_LEN];
    const cl_status_t st = f->read(f->ctx, BOOT_RECORD_ADDR(sector), raw, sizeof(raw));
    if (st != CL_OK) {
        return st;
    }
    if (boot_get32(&raw[0]) != RECORD_MAGIC) {
        return CL_ERR_FORM;
    }
    if (boot_crc32(0U, raw, 12U) != boot_get32(&raw[12])) {
        return CL_ERR_CRC;
    }
    r->seq = boot_get32(&raw[4]);
    r->slot = raw[8];
    r->prev = raw[9];
    r->confirmed = (raw[10] == 1U);
    r->tries = raw[11];
    return CL_OK;
}

/* The newest valid record and the sector it is in. */
static cl_status_t record_find(const boot_flash_t *f, boot_record_t *r, unsigned *sector) {
    boot_record_t a;
    boot_record_t b;
    const bool a_ok = record_read(f, 0U, &a) == CL_OK;
    const bool b_ok = record_read(f, 1U, &b) == CL_OK;
    if (!a_ok && !b_ok) {
        return CL_ERR_STATE;
    }
    *sector = (b_ok && (!a_ok || b.seq > a.seq)) ? 1U : 0U;
    *r = (*sector == 1U) ? b : a;
    return CL_OK;
}

cl_status_t boot_record_load(const boot_flash_t *f, boot_record_t *r) {
    unsigned sector;
    return record_find(f, r, &sector);
}

/* The new record goes to the OTHER sector. Until its last byte is in flash, the
 * old record is untouched and still counts. */
cl_status_t boot_record_store(const boot_flash_t *f, boot_record_t *r) {
    boot_record_t old = {0};
    unsigned sector = 1U;
    const bool have_old = record_find(f, &old, &sector) == CL_OK;
    const uint32_t addr = BOOT_RECORD_ADDR(1U - sector);
    r->seq = have_old ? old.seq + 1U : 1U;

    uint8_t raw[RECORD_LEN];
    boot_put32(&raw[0], RECORD_MAGIC);
    boot_put32(&raw[4], r->seq);
    raw[8] = r->slot;
    raw[9] = r->prev;
    raw[10] = r->confirmed ? 1U : 0U;
    raw[11] = r->tries;
    boot_put32(&raw[12], boot_crc32(0U, raw, 12U));

    cl_status_t st = f->erase(f->ctx, addr);
    if (st == CL_OK) {
        st = f->program(f->ctx, addr, raw, sizeof(raw));
    }
    uint8_t back[RECORD_LEN];
    if (st == CL_OK) {
        st = f->read(f->ctx, addr, back, sizeof(back));
    }
    if (st == CL_OK && memcmp(raw, back, sizeof(raw)) != 0) {
        st = CL_ERR_DEVICE;
    }
    return st;
}

/* ------------------------------------------------------------- decisions */

/* The new record could not be written, for example because its sector is worn out. The old record
 * still counts, so the image on trial is not started: nobody would count its tries. The image
 * before it is good, so start that one. */
static cl_status_t start_previous(const boot_flash_t *f, const boot_record_t *r, cl_status_t why,
                                  uint8_t *slot) {
    boot_header_t h;
    if (r->prev == BOOT_NO_SLOT || boot_image_check(f, r->prev, &h) != CL_OK) {
        return why;
    }
    *slot = r->prev;
    return CL_OK;
}

cl_status_t boot_select(const boot_flash_t *f, uint8_t *slot) {
    boot_record_t r;
    boot_header_t h;
    cl_status_t st = boot_record_load(f, &r);
    if (st != CL_OK) {
        return st; /* nothing installed yet */
    }
    if (!r.confirmed) {
        if (r.tries > 0U && boot_image_check(f, r.slot, &h) == CL_OK) {
            /* Count the try BEFORE starting the image: it may never come back. */
            r.tries--;
            st = boot_record_store(f, &r);
            if (st != CL_OK) {
                return start_previous(f, &r, st, slot);
            }
            *slot = r.slot;
            return CL_OK;
        }
        if (r.prev == BOOT_NO_SLOT) {
            return CL_ERR_STATE; /* the very first image failed: nothing to go back to */
        }
        r.slot = r.prev; /* roll back */
        r.confirmed = true;
        st = boot_record_store(f, &r);
        if (st != CL_OK) {
            return start_previous(f, &r, st, slot);
        }
    }
    *slot = r.slot;
    return boot_image_check(f, r.slot, &h);
}

cl_status_t boot_confirm(const boot_flash_t *f, uint8_t running) {
    boot_record_t r;
    const cl_status_t st = boot_record_load(f, &r);
    if (st != CL_OK || r.confirmed || r.slot != running) {
        return st;
    }
    r.confirmed = true;
    return boot_record_store(f, &r);
}
