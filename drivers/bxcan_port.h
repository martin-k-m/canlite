/* The three things bxcan.c needs from the machine: read a register, write a register,
 * and hold off interrupts for a moment.
 *
 * On Arm these are single instructions. On a computer there is no such register, so the
 * functions below come from models/bxcan_model.c, a fake controller. They are chosen
 * at compile time, so the driver on the chip pays nothing for being testable.
 */
#ifndef CANLITE_BXCAN_PORT_H
#define CANLITE_BXCAN_PORT_H

#include <stdint.h>

#if defined(__arm__)

/* volatile: every access in the C code is one access on the bus, in the written order. */
static inline uint32_t bxcan_rd(const volatile uint32_t *reg) {
    return *reg;
}

static inline void bxcan_wr(volatile uint32_t *reg, uint32_t value) {
    *reg = value;
}

/* Returns the old state, so a caller that already had interrupts off keeps them off.
 * The "memory" clobber stops the compiler from moving memory accesses out of the section. */
static inline uint32_t bxcan_irq_save(void) {
    uint32_t primask;
    __asm volatile("mrs %0, primask\n\tcpsid i" : "=r"(primask) : : "memory");
    return primask;
}

static inline void bxcan_irq_restore(uint32_t primask) {
    __asm volatile("msr primask, %0" : : "r"(primask) : "memory");
}

#else

uint32_t bxcan_rd(const volatile uint32_t *reg);
void bxcan_wr(volatile uint32_t *reg, uint32_t value);
uint32_t bxcan_irq_save(void);
void bxcan_irq_restore(uint32_t primask);

#endif

#endif
