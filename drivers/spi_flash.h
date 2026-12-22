/* Driver for the SPI NOR flash modelled in models/flash_model.h.
 *
 * Firmware style, like temp_sensor.h: no heap, caller-owned state, bounded
 * waits, a status code from everything. Reads block (they are one short SPI
 * transfer each); programming and erasing are jobs that you advance by calling
 * flash_poll() from the main loop, one SPI transaction per call, because the
 * chip is busy for a long time and the CPU should not sit waiting.
 *
 * A job runs: write enable -> check WEL -> command -> poll status until idle,
 * and a program job repeats that for each page it touches.
 */
#ifndef CANLITE_SPI_FLASH_H
#define CANLITE_SPI_FLASH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "canlite/hal.h"

#define FLASH_DRV_MAX_BUSY_POLLS 100U
#define FLASH_DRV_READ_CHUNK 64U

typedef enum {
    FD_UNINIT = 0,
    FD_IDLE,
    FD_WREN,       /* send write enable */
    FD_CHECK_WEL,  /* read status: is the write-enable latch set? */
    FD_COMMAND,    /* send the program or erase command */
    FD_WAIT_BUSY,  /* read status until WIP clears */
    FD_ERROR
} flash_drv_state_t;

typedef enum { FD_JOB_NONE = 0, FD_JOB_PROGRAM, FD_JOB_ERASE } flash_job_t;

typedef struct {
    spi_hal_t hal;
    flash_drv_state_t state;
    flash_job_t job;
    cl_status_t last_error;
    uint32_t addr;        /* where the current page or sector starts/continues */
    const uint8_t *data;  /* program source, must stay valid until done */
    size_t remaining;
    size_t chunk;         /* bytes in the page being programmed right now */
    uint16_t busy_polls;
    uint8_t tx[4U + 256U];
    uint8_t rx[4U + FLASH_DRV_READ_CHUNK];
} flash_drv_t;

/* Reads the JEDEC id and checks it. Blocks for one short transfer. */
cl_status_t flash_drv_init(flash_drv_t *f, const spi_hal_t *hal);
/* Blocking read of len bytes starting at addr. */
cl_status_t flash_drv_read(flash_drv_t *f, uint32_t addr, uint8_t *buf, size_t len);
/* Start programming. The bytes must have been erased first (0xFF). data must stay
 * unchanged until flash_drv_poll() stops returning CL_AGAIN. */
cl_status_t flash_drv_start_program(flash_drv_t *f, uint32_t addr, const uint8_t *data, size_t len);
/* Start erasing the 4 KiB sector that contains addr. */
cl_status_t flash_drv_start_erase_sector(flash_drv_t *f, uint32_t addr);
/* Advance the running job by one SPI transaction. CL_AGAIN: more to do. CL_OK:
 * finished (or nothing running). Negative: the job failed. */
cl_status_t flash_drv_poll(flash_drv_t *f);
bool flash_drv_busy(const flash_drv_t *f);
flash_drv_state_t flash_drv_state(const flash_drv_t *f);

#endif
