/* Startup code: what happens between reset and main().
 *
 * At reset the Cortex-M does two things by itself: it loads the stack pointer
 * from address 0 and jumps to the address stored at address 4. Everything else
 * is up to us: copy .data, clear .bss, call main.
 */
#include <stdint.h>

#include "machine_regs.h"

/* Symbols made by the linker script. Only their addresses mean something. */
extern uint32_t _estack, _sidata, _sdata, _edata, _sbss, _ebss;

int main(void);
void Reset_Handler(void);
void Default_Handler(void);
void HardFault_Handler(void);
void UART0_RX_Handler(void);
void vPortSVCHandler(void);     /* FreeRTOS: starts the first task */
void xPortPendSVHandler(void);  /* FreeRTOS: switches from one task to another */
void xPortSysTickHandler(void); /* FreeRTOS: the 1 ms tick */
void hardfault_report(const uint32_t *frame);

void Reset_Handler(void) {
    const uint32_t *src = &_sidata;
    /* cppcheck-suppress comparePointers ; linker symbols bound one region */
    for (uint32_t *dst = &_sdata; dst < &_edata; dst++) {
        *dst = *src++;
    }
    /* cppcheck-suppress comparePointers ; linker symbols bound one region */
    for (uint32_t *dst = &_sbss; dst < &_ebss; dst++) {
        *dst = 0U;
    }
    (void)main();
    for (;;) {
    }
}

/* Any interrupt we did not expect stops here, where gdb can find it. */
void Default_Handler(void) {
    for (;;) {
    }
}

/* On a fault the CPU pushes r0-r3, r12, lr, pc and xPSR onto whichever stack
 * was in use. Bit 2 of EXC_RETURN (in lr) says which: 0 = main stack, 1 = the
 * task's process stack. Pass that pointer to C so it can print the faulting pc.
 * "naked" keeps the compiler from moving the stack pointer first. */
__attribute__((naked)) void HardFault_Handler(void) {
    __asm volatile("tst lr, #4          \n"
                   "ite eq              \n"
                   "mrseq r0, msp       \n"
                   "mrsne r0, psp       \n"
                   "b hardfault_report  \n");
}

/* The vector table: a stack pointer and then one function address per
 * exception. Entries 0 to 15 are fixed by the Cortex-M; from 16 on they are
 * the chip's interrupts, and interrupt 0 on this machine is UART0 receive. */
typedef void (*vector_t)(void);

__attribute__((section(".isr_vector"), used)) static const vector_t vectors[16 + 32] = {
    (vector_t)(uintptr_t)&_estack, /*  0: initial main stack pointer */
    Reset_Handler,                 /*  1: reset */
    Default_Handler,               /*  2: NMI */
    HardFault_Handler,             /*  3: hard fault */
    Default_Handler,               /*  4: memory management fault */
    Default_Handler,               /*  5: bus fault */
    Default_Handler,               /*  6: usage fault */
    0,
    0,
    0,
    0,                   /*  7-10: reserved */
    vPortSVCHandler,     /* 11: SVCall */
    Default_Handler,     /* 12: debug monitor */
    0,                   /* 13: reserved */
    xPortPendSVHandler,  /* 14: PendSV */
    xPortSysTickHandler, /* 15: SysTick */
    [16 + UART0_RX_IRQ] = UART0_RX_Handler,
    [16 + UART0_RX_IRQ + 1 ... 16 + 31] = Default_Handler,
};
