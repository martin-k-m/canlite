/* The bootloader. It runs first after every reset and does one of two things:
 *   start the image that boot_select() picks, or
 *   wait for a new image over ISO-TP, in CAN frames that come over a UART.
 *
 * It is for an emulated Cortex-M3 in QEMU, not for the STM32F4. This machine has no CAN
 * controller. CAN frames come and go as text on UART1, in the "slcan" format that serial CAN
 * adapters use: t7E0 8 0211... and a carriage return.
 */
#include "canlite/isotp.h"
#include "machine_regs.h"
#include "shared.h"

#define UART1_BASE 0x40005000U
#define UART1_DATA REG32(UART1_BASE + 0x00U)
#define UART1_STATE REG32(UART1_BASE + 0x04U)
#define UART1_CTRL REG32(UART1_BASE + 0x08U)
#define UART1_INTCLEAR REG32(UART1_BASE + 0x0CU)
#define UART1_BAUDDIV REG32(UART1_BASE + 0x10U)
#define UART1_RX_IRQ 2U

#define SYSTICK_CTRL REG32(0xE000E010U)
#define SYSTICK_LOAD REG32(0xE000E014U)
#define SYSTICK_VALUE REG32(0xE000E018U)

#define NVIC_ICER0 REG32(0xE000E180U)
#define NVIC_ICPR0 REG32(0xE000E280U)

#define ID_REQUEST 0x7E0U
#define ID_ANSWER 0x7E8U
#define TRIAL_WATCHDOG_MS 500U /* reset after twice this, see shared.h */

extern uint32_t _estack, _sidata, _sdata, _edata, _sbss, _ebss;

static volatile uint32_t now_ms;

/* ---------------------------------------------------------- console (UART0) */

static void put_char(char c) {
    while ((UART_STATE & UART_STATE_TXFULL) != 0U) {
    }
    UART_DATA = (uint32_t)(uint8_t)c;
}

static void put_text(const char *s) {
    while (*s != '\0') {
        put_char(*s++);
    }
}

static void put_number(uint32_t v) {
    if (v >= 10U) {
        put_number(v / 10U);
    }
    put_char((char)('0' + v % 10U));
}

/* -------------------------------------------------------- CAN frames (UART1) */

static void can_put_char(uint8_t c) {
    while ((UART1_STATE & UART_STATE_TXFULL) != 0U) {
    }
    UART1_DATA = c;
}

static void can_put_hex(uint32_t v, unsigned digits) {
    while (digits-- > 0U) {
        can_put_char((uint8_t)("0123456789ABCDEF"[(v >> (4U * digits)) & 0xFU]));
    }
}

static void can_send(const can_frame_t *f) {
    can_put_char('t');
    can_put_hex(f->id, 3U);
    can_put_hex(f->len, 1U);
    for (unsigned i = 0; i < f->len; i++) {
        can_put_hex(f->data[i], 2U);
    }
    can_put_char('\r');
}

static int hex_value(uint8_t c) {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

/* A line without its end: t, 3 digits of id, 1 digit of length, 2 digits per byte. */
static bool parse_line(const uint8_t *line, unsigned n, can_frame_t *f) {
    if (n < 5U || line[0] != 't') {
        return false;
    }
    for (unsigned i = 1; i < n; i++) {
        if (hex_value(line[i]) < 0) {
            return false;
        }
    }
    f->flags = 0U;
    f->id = ((uint32_t)hex_value(line[1]) << 8U) | ((uint32_t)hex_value(line[2]) << 4U) |
            (uint32_t)hex_value(line[3]);
    f->len = (uint8_t)hex_value(line[4]);
    if (f->len > 8U || n != 5U + 2U * f->len) {
        return false;
    }
    for (unsigned i = 0; i < f->len; i++) {
        f->data[i] = (uint8_t)((hex_value(line[5U + 2U * i]) << 4) | hex_value(line[6U + 2U * i]));
    }
    return true;
}

/* The receive interrupt fills this ring, the main loop empties it. Each side writes
 * only its own index. */
#define RING_LEN 1024U /* a power of two, more than one block of frames */
static volatile uint8_t ring[RING_LEN];
static volatile uint32_t ring_in, ring_out;

static void on_uart1_rx(void) {
    UART1_INTCLEAR = UART_INT_RX;
    while ((UART1_STATE & UART_STATE_RXFULL) != 0U) {
        const uint8_t c = (uint8_t)UART1_DATA;
        if (ring_in - ring_out < RING_LEN) { /* full: drop, ISO-TP will notice */
            ring[ring_in % RING_LEN] = c;
            ring_in++;
        }
    }
}

/* true when a whole frame has arrived. */
static bool can_receive(can_frame_t *f) {
    static uint8_t line[24];
    static unsigned n;
    while (ring_out != ring_in) {
        const uint8_t c = ring[ring_out % RING_LEN];
        ring_out++;
        if (c != '\r') {
            if (n < sizeof(line)) {
                line[n] = c;
            }
            n++;
            continue;
        }
        const unsigned len = n;
        n = 0U;
        if (len <= sizeof(line) && parse_line(line, len, f)) {
            return true;
        }
    }
    return false;
}

/* ------------------------------------------------------------ the two jobs */

static __attribute__((noreturn)) void reset_chip(void) {
    __asm volatile("dsb");
    SCB_AIRCR = SCB_AIRCR_RESET;
    for (;;) {
    }
}

static __attribute__((noreturn)) void wait_for_update(const boot_flash_t *flash) {
    static boot_update_t update;
    static isotp_t tp;
    static uint8_t request[BOOT_REQUEST_MAX];
    static uint8_t answer[BOOT_RESPONSE_MAX];
    const isotp_cfg_t cfg = {.tx_id = ID_ANSWER,
                             .rx_id = ID_REQUEST,
                             .frame_len = 8U,
                             .block_size = 8U,
                             .pad_byte = 0xCCU,
                             .timeout_ms = 5000U};
    boot_update_init(&update, flash);
    (void)isotp_init(&tp, &cfg, request, sizeof(request));
    put_text("boot: waiting for an update\r\n");
    for (;;) {
        can_frame_t f;
        const uint8_t *req;
        size_t len;
        if (can_receive(&f)) {
            (void)isotp_on_frame(&tp, &f, now_ms);
        } else {
            __asm volatile("wfi"); /* sleep until a byte or the next millisecond */
        }
        if (isotp_rx_take(&tp, &req, &len) == CL_OK) {
            const size_t n = boot_update_handle(&update, req, len, answer);
            isotp_rx_release(&tp);
            if (n > 0U) {
                (void)isotp_send(&tp, answer, n, now_ms);
            }
        }
        if (isotp_poll(&tp, now_ms, &f) == CL_OK) {
            can_send(&f);
        } else if (update.reset_wanted && isotp_tx_state(&tp) == ISOTP_TX_IDLE) {
            put_text("boot: reset, flash steps ");
            put_number(MAILBOX->steps);
            put_text("\r\n");
            reset_chip();
        }
    }
}

/* Copy the image to RAM and jump to it, the way the CPU itself starts a program:
 * first word = stack pointer, second word = where to begin. */
static __attribute__((noreturn)) void start_image(const boot_flash_t *flash, uint8_t slot) {
    boot_header_t h;
    boot_record_t r;
    if (boot_image_check(flash, slot, &h) != CL_OK || boot_record_load(flash, &r) != CL_OK ||
        flash->read(flash->ctx, BOOT_SLOT_ADDR(slot) + BOOT_HEADER_LEN, (uint8_t *)APP_RAM_BASE,
                    h.size) != CL_OK) {
        reset_chip();
    }
    put_text("boot: slot ");
    put_number(slot);
    put_text(" version ");
    put_number(h.version);
    /* If the record could not be written, this is the old image and the other one is on trial. */
    const bool trial = !r.confirmed && r.slot == slot;
    MAILBOX->slot = slot;
    put_text(trial ? " on trial, tries left " : " confirmed\r\n");
    if (trial) {
        put_number(r.tries);
        put_text("\r\n");
        /* An image on trial must prove itself before this runs out. */
        WDOG_LOCK = WDOG_UNLOCK;
        WDOG_LOAD = CPU_HZ / 1000U * TRIAL_WATCHDOG_MS;
        WDOG_CTRL = WDOG_CTRL_INT_AND_RESET;
    }
    SYSTICK_CTRL = 0U; /* no interrupt of ours may reach the image */
    UART1_CTRL = 0U;
    NVIC_ICER0 = 1U << UART1_RX_IRQ;
    NVIC_ICPR0 = 1U << UART1_RX_IRQ;
    SCB_VTOR = APP_RAM_BASE;
    const uint32_t *image = (const uint32_t *)APP_RAM_BASE;
    __asm volatile("dsb            \n"
                   "isb            \n"
                   "msr msp, %0    \n"
                   "bx %1          \n"
                   :
                   : "r"(image[0]), "r"(image[1]));
    __builtin_unreachable();
}

static __attribute__((noreturn, used)) void boot_main(void) {
    UART_BAUDDIV = CPU_HZ / 115200U;
    UART_CTRL = UART_CTRL_TXEN;
    UART1_BAUDDIV = CPU_HZ / 115200U;
    UART1_CTRL = UART_CTRL_TXEN | UART_CTRL_RXEN | UART_CTRL_RXIRQEN;
    NVIC_ISER0 = 1U << UART1_RX_IRQ;
    SYSTICK_LOAD = CPU_HZ / 1000U - 1U;
    SYSTICK_VALUE = 0U;
    SYSTICK_CTRL = 7U; /* CPU clock, interrupt, on */

    const boot_flash_t *flash = flash_port_init();
    if (MAILBOX->request == MAILBOX_UPDATE) {
        MAILBOX->request = 0U;
        wait_for_update(flash);
    }
    uint8_t slot;
    if (boot_select(flash, &slot) == CL_OK) {
        start_image(flash, slot);
    }
    put_text("boot: no image to start\r\n");
    wait_for_update(flash);
}

/* ------------------------------------------------------------ reset, vectors */

void on_reset(void);
__attribute__((noreturn)) void on_reset(void) { /* not static: the linker script names it */
    const uint32_t *src = &_sidata;
    for (uint32_t *dst = &_sdata; dst < &_edata; dst++) {
        *dst = *src++;
    }
    for (uint32_t *dst = &_sbss; dst < &_ebss; dst++) {
        *dst = 0U;
    }
    boot_main();
}

static void on_tick(void) {
    now_ms++;
}

static void on_fault(void) {
    put_text("boot: fault\r\n");
    reset_chip();
}

typedef void (*vector_t)(void);
__attribute__((section(".isr_vector"), used)) static const vector_t vectors[16 + 3] = {
    (vector_t)(uintptr_t)&_estack,
    on_reset,
    on_fault, /* NMI */
    on_fault, /* hard fault */
    on_fault,
    on_fault,
    on_fault,
    [15] = on_tick,
    [16 + UART1_RX_IRQ] = on_uart1_rx,
};
