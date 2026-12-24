/* What the bootloader and the application share: the memory map, a few words of RAM
 * that survive a reset, and the flash. */
#ifndef FW_BOOT_SHARED_H
#define FW_BOOT_SHARED_H

#include <stdint.h>

#include "boot.h"

/* The flash array. In QEMU this address is a RAM block, backed by a file, so it keeps
 * its contents when QEMU is killed. The flash rules come from models/nor_model.c. */
#define FLASH_BASE 0x21000000U
/* The application is copied here and runs here. */
#define APP_RAM_BASE 0x20000000U

/* The mailbox: at the end of RAM, outside both programs, so a reset leaves it alone. */
typedef struct {
    uint32_t request; /* MAILBOX_UPDATE: stay in the bootloader and wait for an image */
    uint32_t cut;     /* test only: 0 = never, n = the power goes at flash step n */
    uint32_t tear;    /* test only: how far that step gets, see nor_model.h */
    uint32_t steps;   /* flash steps since power-on */
    uint32_t slot;    /* the bootloader started the image in this slot */
} mailbox_t;
#define MAILBOX ((volatile mailbox_t *)0x203FFF00U)
#define MAILBOX_UPDATE 0x55504454U

/* Watchdog (Arm CMSDK APB watchdog). It counts down; the first time it reaches 0 it
 * raises an NMI, the second time it resets the chip. */
#define WDOG_LOAD REG32(0x40008000U)
#define WDOG_CTRL REG32(0x40008008U)
#define WDOG_LOCK REG32(0x40008C00U)
#define WDOG_UNLOCK 0x1ACCE551U
#define WDOG_CTRL_INT_AND_RESET 0x03U

#define SCB_VTOR REG32(0xE000ED08U)
#define SCB_AIRCR REG32(0xE000ED0CU)
#define SCB_AIRCR_RESET 0x05FA0004U

/* Connects boot/ to the flash. */
const boot_flash_t *flash_port_init(void);

#endif
