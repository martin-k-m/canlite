#include "nor_model.h"

void nor_model_init(nor_model_t *n, volatile uint8_t *mem, size_t size, uint32_t *steps) {
    n->mem = mem;
    n->size = size;
    n->steps = steps;
    n->cut_at = NOR_NEVER;
    n->tear = 0U;
    n->dead = false;
    n->on_cut = NULL;
    n->misuse = 0U;
}

static uint32_t next_random(uint32_t *s) { /* xorshift32 */
    *s ^= *s << 13U;
    *s ^= *s >> 17U;
    *s ^= *s << 5U;
    return *s;
}

/* Bring len bytes to their new value: data, or 0xFF if data is NULL (erase). */
static cl_status_t change(nor_model_t *n, uint32_t addr, const uint8_t *data, size_t len) {
    const bool cut = (*n->steps == n->cut_at);
    (*n->steps)++;
    const bool random = cut && (n->tear & NOR_TEAR_RANDOM) != 0U;
    uint32_t rng = (n->tear & ~NOR_TEAR_RANDOM) * 2654435761U + 1U;
    /* How likely a bit is to have changed, in 1/256. Different for every seed. */
    const uint32_t chance = next_random(&rng) & 0xFFU;

    for (size_t i = 0; i < len; i++) {
        if (cut && !random && i >= n->tear) {
            break;
        }
        const uint8_t old = n->mem[addr + i];
        const uint8_t want = (data == NULL) ? 0xFFU : (uint8_t)(old & data[i]);
        uint8_t done = 0xFFU; /* which bits get their new value */
        if (random) {
            done = 0U;
            for (unsigned bit = 0; bit < 8U; bit++) {
                if (((next_random(&rng) >> 8U) & 0xFFU) < chance) {
                    done |= (uint8_t)(1U << bit);
                }
            }
        }
        n->mem[addr + i] = (uint8_t)((old & (uint8_t)~done) | (want & done));
    }
    if (cut) {
        n->dead = true;
        if (n->on_cut != NULL) {
            n->on_cut();
        }
        return CL_ERR_DEVICE;
    }
    return CL_OK;
}

static cl_status_t nor_read(void *ctx, uint32_t addr, uint8_t *buf, size_t len) {
    nor_model_t *n = ctx;
    if (n->dead) {
        return CL_ERR_DEVICE;
    }
    if (addr > n->size || len > n->size - addr) {
        n->misuse++;
        return CL_ERR_RANGE;
    }
    for (size_t i = 0; i < len; i++) {
        buf[i] = n->mem[addr + i];
    }
    return CL_OK;
}

static cl_status_t nor_erase(void *ctx, uint32_t addr) {
    nor_model_t *n = ctx;
    if (n->dead) {
        return CL_ERR_DEVICE;
    }
    if (addr % BOOT_SECTOR != 0U || addr >= n->size) {
        n->misuse++;
        return CL_ERR_RANGE;
    }
    return change(n, addr, NULL, BOOT_SECTOR);
}

static cl_status_t nor_program(void *ctx, uint32_t addr, const uint8_t *data, size_t len) {
    nor_model_t *n = ctx;
    if (n->dead) {
        return CL_ERR_DEVICE;
    }
    if (len == 0U || addr >= n->size || addr % BOOT_PAGE + len > BOOT_PAGE) {
        n->misuse++;
        return CL_ERR_RANGE;
    }
    for (size_t i = 0; i < len; i++) {
        if ((data[i] & (uint8_t)~n->mem[addr + i]) != 0U) {
            n->misuse++; /* a 0 bit cannot go back to 1 without an erase */
            break;
        }
    }
    return change(n, addr, data, len);
}

boot_flash_t nor_model_flash(nor_model_t *n) {
    const boot_flash_t f = {n, nor_read, nor_erase, nor_program};
    return f;
}
