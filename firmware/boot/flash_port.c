/* The flash at FLASH_BASE, with the power switch that the tests use. */
#include "shared.h"

#include "machine_regs.h"
#include "nor_model.h"

/* The power is gone. Say so and stop; the test then kills the emulator, which loses
 * everything except the flash file. */
static void on_cut(void) {
    __asm volatile("cpsid i");
    for (const char *s = "\r\nPOWER CUT\r\n"; *s != '\0'; s++) {
        while ((UART_STATE & UART_STATE_TXFULL) != 0U) {
        }
        UART_DATA = (uint32_t)(uint8_t)*s;
    }
    for (;;) {
    }
}

const boot_flash_t *flash_port_init(void) {
    static nor_model_t nor;
    static boot_flash_t flash;
    nor_model_init(&nor, (volatile uint8_t *)FLASH_BASE, BOOT_FLASH_SIZE,
                   (uint32_t *)(uintptr_t)&MAILBOX->steps);
    nor.cut_at = MAILBOX->cut - 1U; /* 0 becomes NOR_NEVER */
    nor.tear = MAILBOX->tear;
    nor.on_cut = on_cut;
    flash = nor_model_flash(&nor);
    return &flash;
}
