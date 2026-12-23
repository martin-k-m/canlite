#include "app.h"

#include <stdbool.h>

#include "FreeRTOS.h"
#include "machine_regs.h"
#include "shared.h"
#include "task.h"
#include "uart.h"

static const boot_flash_t *flash;
static bool confirmed;

void app_update_init(void) {
    flash = flash_port_init();
#if FW_HANG
    for (;;) { /* a bad release: it never gets to work, so the watchdog ends it */
    }
#endif
}

void app_update_print(void) {
    boot_record_t r;
    const bool ok = boot_record_load(flash, &r) == CL_OK;
    uart_lock();
    uart_puts("version ");
    uart_put_u32(FW_VERSION);
    uart_puts(" slot ");
    uart_put_u32(ok ? r.slot : BOOT_NO_SLOT);
    uart_puts(ok && r.confirmed ? " confirmed, flash steps " : " on trial, flash steps ");
    uart_put_u32(MAILBOX->steps);
    uart_puts("\n");
    uart_unlock();
}

/* Only the can task calls this, so there is no race for the flash. */
void app_update_healthy(void) {
    if (confirmed) {
        return;
    }
    confirmed = boot_confirm(flash) == CL_OK;
    if (confirmed) {
        WDOG_LOCK = WDOG_UNLOCK;
        WDOG_CTRL = 0U;
        app_update_print();
    }
}

void app_update_request(void) {
    MAILBOX->request = MAILBOX_UPDATE;
    __asm volatile("dsb");
    SCB_AIRCR = SCB_AIRCR_RESET;
    for (;;) {
    }
}
