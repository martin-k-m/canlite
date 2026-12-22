#include "spi_flash.h"

#include <string.h>

#include "flash_model.h"

static uint32_t page_room(uint32_t addr) {
    return FLASH_PAGE - (addr & (FLASH_PAGE - 1U));
}

/* Transfer that keeps the answer (rx holds at most 4 + FLASH_DRV_READ_CHUNK bytes). */
static cl_status_t xfer(flash_drv_t *f, size_t len) {
    return f->hal.transfer(f->hal.ctx, f->tx, f->rx, len);
}

/* Transfer where the answer is not needed: a page program is 260 bytes long and
 * would not fit the small rx buffer. */
static cl_status_t xfer_tx_only(flash_drv_t *f, size_t len) {
    return f->hal.transfer(f->hal.ctx, f->tx, NULL, len);
}

static void put_addr(uint8_t *out, uint32_t addr) {
    out[0] = (uint8_t)(addr >> 16U);
    out[1] = (uint8_t)(addr >> 8U);
    out[2] = (uint8_t)addr;
}

static void fail(flash_drv_t *f, cl_status_t why) {
    f->state = FD_ERROR;
    f->last_error = why;
    f->job = FD_JOB_NONE;
}

cl_status_t flash_drv_init(flash_drv_t *f, const spi_hal_t *hal) {
    if (f == NULL || hal == NULL || hal->transfer == NULL) {
        return CL_ERR_ARG;
    }
    memset(f, 0, sizeof(*f));
    f->hal = *hal;
    f->tx[0] = FLASH_CMD_RDID;
    cl_status_t st = xfer(f, 4U);
    if (st != CL_OK) {
        return st;
    }
    if (f->rx[1] != 0xEFU || f->rx[2] != 0x40U || f->rx[3] != 0x15U) {
        f->state = FD_ERROR;
        f->last_error = CL_ERR_DEVICE;
        return CL_ERR_DEVICE; /* nobody there, or the wrong chip */
    }
    f->state = FD_IDLE;
    return CL_OK;
}

cl_status_t flash_drv_read(flash_drv_t *f, uint32_t addr, uint8_t *buf, size_t len) {
    if (f == NULL || buf == NULL) {
        return CL_ERR_ARG;
    }
    if (f->state == FD_UNINIT || f->state == FD_ERROR) {
        return CL_ERR_STATE;
    }
    if (f->job != FD_JOB_NONE) {
        return CL_ERR_BUSY; /* the chip ignores reads while it is busy */
    }
    if (len == 0U || addr >= FLASH_SIZE || len > FLASH_SIZE - addr) {
        return CL_ERR_RANGE;
    }
    size_t done = 0U;
    while (done < len) {
        const size_t n =
            ((len - done) < FLASH_DRV_READ_CHUNK) ? (len - done) : FLASH_DRV_READ_CHUNK;
        f->tx[0] = FLASH_CMD_READ;
        put_addr(&f->tx[1], addr + (uint32_t)done);
        memset(&f->tx[4], 0xFF, n);
        cl_status_t st = xfer(f, 4U + n);
        if (st != CL_OK) {
            return st;
        }
        memcpy(&buf[done], &f->rx[4], n);
        done += n;
    }
    return CL_OK;
}

cl_status_t flash_drv_start_program(flash_drv_t *f, uint32_t addr, const uint8_t *data,
                                    size_t len) {
    if (f == NULL || data == NULL) {
        return CL_ERR_ARG;
    }
    if (f->state != FD_IDLE) {
        return (f->state == FD_ERROR || f->state == FD_UNINIT) ? CL_ERR_STATE : CL_ERR_BUSY;
    }
    if (len == 0U || addr >= FLASH_SIZE || len > FLASH_SIZE - addr) {
        return CL_ERR_RANGE;
    }
    f->job = FD_JOB_PROGRAM;
    f->addr = addr;
    f->data = data;
    f->remaining = len;
    f->busy_polls = 0U;
    f->state = FD_WREN;
    return CL_OK;
}

cl_status_t flash_drv_start_erase_sector(flash_drv_t *f, uint32_t addr) {
    if (f == NULL) {
        return CL_ERR_ARG;
    }
    if (f->state != FD_IDLE) {
        return (f->state == FD_ERROR || f->state == FD_UNINIT) ? CL_ERR_STATE : CL_ERR_BUSY;
    }
    if (addr >= FLASH_SIZE) {
        return CL_ERR_RANGE;
    }
    f->job = FD_JOB_ERASE;
    f->addr = addr & ~(FLASH_SECTOR - 1U);
    f->remaining = 0U;
    f->busy_polls = 0U;
    f->state = FD_WREN;
    return CL_OK;
}

bool flash_drv_busy(const flash_drv_t *f) {
    return f->state == FD_WREN || f->state == FD_CHECK_WEL || f->state == FD_COMMAND ||
           f->state == FD_WAIT_BUSY;
}

flash_drv_state_t flash_drv_state(const flash_drv_t *f) {
    return f->state;
}

cl_status_t flash_drv_poll(flash_drv_t *f) {
    if (f == NULL) {
        return CL_ERR_ARG;
    }
    cl_status_t st;
    switch (f->state) {
    case FD_UNINIT:
        return CL_ERR_STATE;
    case FD_ERROR:
        return f->last_error;
    case FD_IDLE:
        return CL_OK;
    case FD_WREN:
        f->tx[0] = FLASH_CMD_WREN;
        st = xfer_tx_only(f, 1U);
        if (st != CL_OK) {
            fail(f, st);
            return st;
        }
        f->state = FD_CHECK_WEL;
        return CL_AGAIN;
    case FD_CHECK_WEL:
        f->tx[0] = FLASH_CMD_RDSR;
        f->tx[1] = 0xFFU;
        st = xfer(f, 2U);
        if (st != CL_OK) {
            fail(f, st);
            return st;
        }
        if ((f->rx[1] & FLASH_SR_WEL) == 0U) {
            fail(f, CL_ERR_DEVICE); /* write enable did not stick: write protected or busy */
            return CL_ERR_DEVICE;
        }
        f->state = FD_COMMAND;
        return CL_AGAIN;
    case FD_COMMAND:
        if (f->job == FD_JOB_PROGRAM) {
            size_t room = page_room(f->addr);
            f->chunk = (f->remaining < room) ? f->remaining : room;
            f->tx[0] = FLASH_CMD_PP;
            put_addr(&f->tx[1], f->addr);
            memcpy(&f->tx[4], f->data, f->chunk);
            st = xfer_tx_only(f, 4U + f->chunk);
        } else {
            f->tx[0] = FLASH_CMD_SE;
            put_addr(&f->tx[1], f->addr);
            st = xfer_tx_only(f, 4U);
        }
        if (st != CL_OK) {
            fail(f, st);
            return st;
        }
        f->busy_polls = 0U;
        f->state = FD_WAIT_BUSY;
        return CL_AGAIN;
    case FD_WAIT_BUSY:
        f->tx[0] = FLASH_CMD_RDSR;
        f->tx[1] = 0xFFU;
        st = xfer(f, 2U);
        if (st != CL_OK) {
            fail(f, st);
            return st;
        }
        if ((f->rx[1] & FLASH_SR_WIP) != 0U) {
            f->busy_polls++;
            if (f->busy_polls >= FLASH_DRV_MAX_BUSY_POLLS) {
                fail(f, CL_ERR_TIMEOUT);
                return CL_ERR_TIMEOUT;
            }
            return CL_AGAIN;
        }
        if (f->job == FD_JOB_PROGRAM) {
            f->addr += (uint32_t)f->chunk;
            f->data += f->chunk;
            f->remaining -= f->chunk;
            if (f->remaining > 0U) {
                f->state = FD_WREN; /* next page */
                return CL_AGAIN;
            }
        }
        f->job = FD_JOB_NONE;
        f->state = FD_IDLE;
        return CL_OK;
    }
    return CL_ERR_STATE;
}
