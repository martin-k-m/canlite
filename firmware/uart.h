/* UART console: sending polls a status bit, receiving is interrupt driven. */
#ifndef FW_UART_H
#define FW_UART_H

#include <stdint.h>

/* Set up UART0 and the queue that the receive interrupt fills. Call once,
 * before the scheduler starts. */
void uart_init(void);
/* Block the calling task until a character arrives. */
char uart_getc(void);
/* Characters lost because the queue was full, and interrupts taken. */
uint32_t uart_rx_dropped(void);
uint32_t uart_rx_interrupts(void);

/* Printing without printf (no heap, small code). Take the lock around a line
 * so that two tasks cannot mix their output. */
void uart_lock(void);
void uart_unlock(void);
void uart_puts(const char *s);
void uart_put_u32(uint32_t v);
void uart_put_hex(uint32_t v);      /* 8 digits */
void uart_put_milli(int32_t milli); /* 23500 prints as 23.500 */

#endif
