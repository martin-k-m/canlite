/* Reset code and vector table for an STM32F4. Same idea as firmware/startup.c. */
#include <stdint.h>

#include "board_regs.h"

extern uint32_t _estack, _sidata, _sdata, _edata, _sbss, _ebss;

int main(void);
void Reset_Handler(void);
void Default_Handler(void);
void SysTick_Handler(void);
void CAN1_TX_Handler(void);
void CAN1_RX0_Handler(void);
void CAN1_SCE_Handler(void);

void Reset_Handler(void) {
    const uint32_t *src = &_sidata;
    for (uint32_t *dst = &_sdata; dst < &_edata; dst++) {
        *dst = *src++;
    }
    for (uint32_t *dst = &_sbss; dst < &_ebss; dst++) {
        *dst = 0U;
    }
    (void)main();
    for (;;) {
    }
}

void Default_Handler(void) {
    for (;;) {
    }
}

typedef void (*vector_t)(void);

/* 82 interrupts on an F405 or F407. An F446 has more, none of them used here. */
__attribute__((section(".isr_vector"), used)) static const vector_t vectors[16 + 82] = {
    [0] = (vector_t)(uintptr_t)&_estack,
    [1] = Reset_Handler,
    [2 ... 14] = Default_Handler,
    [15] = SysTick_Handler,
    [16 ... 16 + IRQ_CAN1_TX - 1] = Default_Handler,
    [16 + IRQ_CAN1_TX] = CAN1_TX_Handler,
    [16 + IRQ_CAN1_RX0] = CAN1_RX0_Handler,
    [16 + IRQ_CAN1_RX0 + 1] = Default_Handler,
    [16 + IRQ_CAN1_SCE] = CAN1_SCE_Handler,
    [16 + IRQ_CAN1_SCE + 1 ... 16 + 81] = Default_Handler,
};
