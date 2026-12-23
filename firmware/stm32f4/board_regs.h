/* The few registers around the CAN controller that this firmware touches.
 * Addresses, offsets and bits are compared with ST's stm32f407xx.h (v2.6.12) by
 * `make bxcan-regs-check`. SysTick and NVIC belong to the Arm core and are not in that
 * header; their addresses are from memory of the Armv7-M manual and work in Renode. */
#ifndef BOARD_REGS_H
#define BOARD_REGS_H

#include <stdint.h>

#define REG(base, off) (*(volatile uint32_t *)((base) + (off)))

#define CAN1_ADDR 0x40006400U
#define RCC_ADDR 0x40023800U
#define GPIOA_ADDR 0x40020000U
#define GPIOB_ADDR 0x40020400U
#define USART2_ADDR 0x40004400U

#define IRQ_CAN1_TX 19
#define IRQ_CAN1_RX0 20
#define IRQ_CAN1_SCE 22

#define RCC_CR_OFF 0x00U
#define RCC_CFGR_OFF 0x08U
#define RCC_APB1RSTR_OFF 0x20U
#define RCC_AHB1ENR_OFF 0x30U
#define RCC_APB1ENR_OFF 0x40U
#define RCC_HSEON (1U << 16U)
#define RCC_HSERDY (1U << 17U)
#define RCC_HSEBYP (1U << 18U)
#define RCC_SW_IS_HSE 1U
#define RCC_SWS_IS_HSE (1U << 2U)
#define RCC_SWS_MASK (3U << 2U)
#define RCC_EN_GPIOA (1U << 0U)
#define RCC_EN_GPIOB (1U << 1U)
#define RCC_EN_USART2 (1U << 17U)
#define RCC_EN_CAN1 (1U << 25U)

#define GPIO_MODER_OFF 0x00U
#define GPIO_PUPDR_OFF 0x0CU
#define GPIO_AFR_OFF 0x20U

#define USART_SR_OFF 0x00U
#define USART_DR_OFF 0x04U
#define USART_BRR_OFF 0x08U
#define USART_CR1_OFF 0x0CU
#define USART_TXE (1U << 7U)
#define USART_UE (1U << 13U)
#define USART_TE (1U << 3U)

#define SYSTICK_ADDR 0xE000E010U /* CTRL, LOAD, VAL */
#define SYSTICK_ON 7U            /* enable, interrupt, core clock */
#define SYSTICK_COUNTED (1U << 16U)
#define NVIC_ISER0 0xE000E100U
#define NVIC_IPR0 0xE000E400U

#endif
