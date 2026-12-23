/* What the FreeRTOS firmware does when it is an updatable image. */
#ifndef FW_BOOT_APP_H
#define FW_BOOT_APP_H

/* Call first in main. */
void app_update_init(void);
/* Call when the firmware has seen itself work. The first call makes it permanent. */
void app_update_healthy(void);
/* Print version, slot and state. */
void app_update_print(void);
/* Restart into the bootloader, to receive a new image. */
void app_update_request(void);

#endif
