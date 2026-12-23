/* Memory-mapped NOR flash with a power switch.
 *
 * The rules: erase sets a whole sector to 0xFF; programming can only turn 1 bits
 * into 0 and must stay inside one page. (models/flash_model.c is the chip behind an
 * SPI bus. This one has no bus, so a test can run it thousands of times.)
 *
 * The power switch: say at which step the power goes, and how far that step got.
 * After the cut every call fails and nothing in the array changes any more.
 */
#ifndef CANLITE_NOR_MODEL_H
#define CANLITE_NOR_MODEL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "boot.h"

#define NOR_NEVER 0xFFFFFFFFU
#define NOR_TEAR_RANDOM 0x80000000U

typedef struct {
    volatile uint8_t *mem;
    size_t size;
    uint32_t *steps; /* erase and program steps so far; the caller owns the counter */
    uint32_t cut_at; /* the step (0 = first) that is interrupted, or NOR_NEVER */
    /* How far the interrupted step gets. A plain number: that many bytes are done, in
     * order. NOR_TEAR_RANDOM | seed: each bit that should change has or has not, at
     * random. */
    uint32_t tear;
    bool dead;            /* the power is off */
    void (*on_cut)(void); /* may be NULL */
    uint32_t misuse;      /* programmed a 0 bit back to 1, crossed a page, bad address */
} nor_model_t;

void nor_model_init(nor_model_t *n, volatile uint8_t *mem, size_t size, uint32_t *steps);
boot_flash_t nor_model_flash(nor_model_t *n);

#endif
