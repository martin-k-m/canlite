#include "uart.h"

#include "FreeRTOS.h"
#include "machine_regs.h"
#include "queue.h"
#include "semphr.h"

#define RX_QUEUE_LEN 64U

/* All memory for the queue and the mutex is static: there is no heap. */
static StaticQueue_t rx_queue_mem;
static uint8_t rx_queue_storage[RX_QUEUE_LEN];
static QueueHandle_t rx_queue;
static StaticSemaphore_t tx_lock_mem;
static SemaphoreHandle_t tx_lock;

static volatile uint32_t rx_dropped;
static volatile uint32_t rx_interrupts;

void uart_init(void) {
    rx_queue = xQueueCreateStatic(RX_QUEUE_LEN, 1U, rx_queue_storage, &rx_queue_mem);
    tx_lock = xSemaphoreCreateMutexStatic(&tx_lock_mem);
    configASSERT(rx_queue != NULL && tx_lock != NULL);

    UART_BAUDDIV = CPU_HZ / 115200U;
    UART_CTRL = UART_CTRL_TXEN | UART_CTRL_RXEN | UART_CTRL_RXIRQEN;

    /* An interrupt that calls FreeRTOS must not be more urgent than
     * configMAX_SYSCALL_INTERRUPT_PRIORITY. On Cortex-M a BIGGER number is a
     * LESS urgent priority, so 0xC0 is safely below 0x80. */
    NVIC_IPR(UART0_RX_IRQ) = 0xC0U;
    NVIC_ISER0 = 1U << UART0_RX_IRQ;
}

/* The interrupt does the least it can: take the byte, put it in the queue,
 * and ask for a task switch if that woke a more important task. */
void UART0_RX_Handler(void);
void UART0_RX_Handler(void) {
    BaseType_t woken = pdFALSE;
    rx_interrupts++;
    UART_INTCLEAR = UART_INT_RX;
    while ((UART_STATE & UART_STATE_RXFULL) != 0U) {
        uint8_t c = (uint8_t)UART_DATA; /* reading empties the receiver */
        if (xQueueSendFromISR(rx_queue, &c, &woken) != pdPASS) {
            rx_dropped++;
        }
    }
    portYIELD_FROM_ISR(woken);
}

char uart_getc(void) {
    uint8_t c = 0;
    while (xQueueReceive(rx_queue, &c, portMAX_DELAY) != pdPASS) {
    }
    return (char)c;
}

uint32_t uart_rx_dropped(void) {
    return rx_dropped;
}

uint32_t uart_rx_interrupts(void) {
    return rx_interrupts;
}

void uart_lock(void) {
    (void)xSemaphoreTake(tx_lock, portMAX_DELAY);
}

void uart_unlock(void) {
    (void)xSemaphoreGive(tx_lock);
}

static void uart_putc(char c) {
    while ((UART_STATE & UART_STATE_TXFULL) != 0U) {
    }
    UART_DATA = (uint32_t)(uint8_t)c;
}

void uart_puts(const char *s) {
    while (*s != '\0') {
        if (*s == '\n') {
            uart_putc('\r');
        }
        uart_putc(*s++);
    }
}

void uart_put_u32(uint32_t v) {
    char digits[10];
    unsigned n = 0;
    do {
        digits[n++] = (char)('0' + v % 10U);
        v /= 10U;
    } while (v != 0U);
    while (n > 0U) {
        uart_putc(digits[--n]);
    }
}

void uart_put_hex(uint32_t v) {
    for (int shift = 28; shift >= 0; shift -= 4) {
        uart_putc("0123456789abcdef"[(v >> (unsigned)shift) & 0xFU]);
    }
}

void uart_put_milli(int32_t milli) {
    uint32_t m = (milli < 0) ? (0U - (uint32_t)milli) : (uint32_t)milli;
    if (milli < 0) {
        uart_putc('-');
    }
    uart_put_u32(m / 1000U);
    uart_putc('.');
    uart_putc((char)('0' + (m / 100U) % 10U));
    uart_putc((char)('0' + (m / 10U) % 10U));
    uart_putc((char)('0' + m % 10U));
}
