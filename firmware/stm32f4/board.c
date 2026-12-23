#include "board.h"

#include "board_regs.h"

static volatile uint32_t ticks; /* written by one interrupt, read whole: volatile is enough */

void SysTick_Handler(void);

void SysTick_Handler(void) {
    ticks++;
}

uint32_t board_ms(void *ctx) {
    (void)ctx;
    return ticks;
}

static bool wait_rcc(uint32_t off, uint32_t mask, uint32_t want) {
    for (uint32_t i = 0; i < 200000U; i++) {
        if ((REG(RCC_ADDR, off) & mask) == want) {
            return true;
        }
    }
    return false;
}

/* Put one pin on its alternate function. */
static void pin_af(uint32_t port, uint32_t pin, uint32_t af) {
    const uint32_t afr = GPIO_AFR_OFF + 4U * (pin / 8U);
    const uint32_t shift = 4U * (pin % 8U);
    REG(port, afr) = (REG(port, afr) & ~(0xFU << shift)) | (af << shift);
    REG(port, GPIO_MODER_OFF) =
        (REG(port, GPIO_MODER_OFF) & ~(3U << (2U * pin))) | (2U << (2U * pin));
}

bool board_init(void) {
    /* The crystal straight into the core and the buses: 8 MHz everywhere, no PLL, no flash wait
     * states. Slow, but easy to check, and 8 MHz divides evenly to 500 kbit/s. */
#ifdef BOARD_HSE_BYPASS /* Nucleo boards feed 8 MHz from the debugger chip */
    REG(RCC_ADDR, RCC_CR_OFF) |= RCC_HSEBYP;
#endif
    REG(RCC_ADDR, RCC_CR_OFF) |= RCC_HSEON;
    const bool crystal = wait_rcc(RCC_CR_OFF, RCC_HSERDY, RCC_HSERDY);
    if (crystal) {
        REG(RCC_ADDR, RCC_CFGR_OFF) |= RCC_SW_IS_HSE;
        (void)wait_rcc(RCC_CFGR_OFF, RCC_SWS_MASK, RCC_SWS_IS_HSE);
    }

    REG(RCC_ADDR, RCC_AHB1ENR_OFF) |= RCC_EN_GPIOA | RCC_EN_GPIOB;
    REG(RCC_ADDR, RCC_APB1ENR_OFF) |= RCC_EN_CAN1 | RCC_EN_USART2;
    (void)REG(RCC_ADDR, RCC_APB1ENR_OFF); /* give the clocks time before the first access */
    REG(RCC_ADDR, RCC_APB1RSTR_OFF) |=
        RCC_EN_CAN1; /* start from reset values, also after a warm start */
    REG(RCC_ADDR, RCC_APB1RSTR_OFF) &= ~RCC_EN_CAN1;

    /* Pin functions from ST's STM32_open_pin_data (GPIO-STM32F417): PB8 CAN1_RX and PB9 CAN1_TX
     * are AF9, PA2 USART2_TX is AF7. */
    REG(GPIOB_ADDR, GPIO_PUPDR_OFF) |= 1U << 16U; /* pull PB8 up: a loose wire reads recessive */
    pin_af(GPIOB_ADDR, 8, 9);
    pin_af(GPIOB_ADDR, 9, 9);
    pin_af(GPIOA_ADDR, 2, 7);

    const uint32_t hz =
        crystal ? BOARD_PCLK1_HZ : 16000000U; /* the internal oscillator is 16 MHz */
    REG(USART2_ADDR, USART_BRR_OFF) = (hz + 57600U) / 115200U;
    REG(USART2_ADDR, USART_CR1_OFF) = USART_UE | USART_TE;

    REG(SYSTICK_ADDR, 4U) = hz / 1000U - 1U;
    REG(SYSTICK_ADDR, 8U) = 0;
    REG(SYSTICK_ADDR, 0U) = SYSTICK_ON;
    return crystal;
}

void board_can_irqs_on(void) {
    /* Same priority for all three: the driver needs that they do not interrupt each other. */
    static const uint8_t irqs[3] = {IRQ_CAN1_TX, IRQ_CAN1_RX0, IRQ_CAN1_SCE};
    for (unsigned i = 0; i < 3U; i++) {
        ((volatile uint8_t *)NVIC_IPR0)[irqs[i]] = 0x40U;
        *(volatile uint32_t *)NVIC_ISER0 = 1U << irqs[i];
    }
}

void board_block_interrupts_ms(uint32_t ms) {
    __asm volatile("cpsid i" : : : "memory");
    /* The tick interrupt is off too, so look at the timer itself. */
    (void)REG(SYSTICK_ADDR, 0U);
    while (ms > 0U) {
        if ((REG(SYSTICK_ADDR, 0U) & SYSTICK_COUNTED) != 0U) {
            ms--;
        }
    }
    __asm volatile("cpsie i" : : : "memory");
}

void board_sleep(void) {
    __asm volatile("wfi"); /* the tick wakes us after 1 ms at the latest */
}

void board_print(const char *s) {
    for (; *s != '\0'; s++) {
        for (uint32_t i = 0; i < 100000U && (REG(USART2_ADDR, USART_SR_OFF) & USART_TXE) == 0U;
             i++) {
        }
        REG(USART2_ADDR, USART_DR_OFF) = (uint8_t)*s;
    }
}

void board_print_u32(uint32_t v) {
    char buf[11];
    unsigned pos = sizeof(buf) - 1U;
    buf[pos] = '\0';
    do {
        buf[--pos] = (char)('0' + v % 10U);
        v /= 10U;
    } while (v != 0U);
    board_print(&buf[pos]);
}
