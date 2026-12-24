/* Clock, pins, serial port and millisecond clock of an STM32F4 board with an 8 MHz crystal. */
#ifndef BOARD_H
#define BOARD_H

#include <stdbool.h>
#include <stdint.h>

#define BOARD_PCLK1_HZ 8000000U

/* false: the crystal did not start. The internal oscillator is not good enough for CAN: up to 8%
 * off over the temperature range (DS10693 Rev 11, table 41). */
bool board_init(void);
uint32_t board_ms(void *ctx);
void board_can_irqs_on(void);
/* Keep all interrupts off for about this long, to provoke a FIFO overrun. */
void board_block_interrupts_ms(uint32_t ms);
void board_sleep(void);
void board_print(const char *s);
void board_print_u32(uint32_t v);

#endif
