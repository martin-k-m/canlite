#include "flash_model.h"

#include <string.h>

void flash_model_init(flash_model_t *f) {
    memset(f, 0, sizeof(*f));
    memset(f->mem, 0xFF, sizeof(f->mem)); /* a new chip is erased */
    f->state = FM_CMD;
    f->program_polls = 2U;
    f->erase_polls = 5U;
}

static uint8_t status(const flash_model_t *f) {
    return (uint8_t)((f->wip ? FLASH_SR_WIP : 0U) | (f->wel ? FLASH_SR_WEL : 0U));
}

/* Each status read moves a busy operation closer to done. */
static void tick_busy(flash_model_t *f) {
    if (f->wip && f->polls_left > 0U) {
        f->polls_left--;
        if (f->polls_left == 0U) {
            f->wip = false;
            f->wel = false; /* write enable clears when the operation ends */
        }
    }
}

static void start_busy(flash_model_t *f, uint8_t polls) {
    f->wip = true;
    f->polls_left = polls;
}

static uint8_t on_select(void *ctx) {
    flash_model_t *f = (flash_model_t *)ctx;
    f->state = FM_CMD;
    f->addr_bytes = 0U;
    f->addr = 0U;
    f->page_len = 0U;
    f->id_index = 0U;
    f->pending_commit = false;
    return 0xFFU;
}

static uint8_t on_command(flash_model_t *f, uint8_t cmd) {
    f->cmd = cmd;
    if (f->powered_down) {
        if (cmd == FLASH_CMD_RPD) {
            f->pending_commit = true; /* released when CS goes high */
        }
        f->state = FM_IGNORE;
        return 0U;
    }
    if (f->wip && cmd != FLASH_CMD_RDSR) {
        f->ignored_while_busy++;
        f->state = FM_IGNORE;
        return 0U;
    }
    switch (cmd) {
    case FLASH_CMD_RDSR:
        tick_busy(f);
        f->state = FM_STATUS;
        return status(f);
    case FLASH_CMD_RDSR2:
        f->state = FM_STATUS2;
        return 0U;
    case FLASH_CMD_PD:
        f->pending_commit = true; /* takes effect when CS goes high */
        f->state = FM_IGNORE;
        return 0U;
    case FLASH_CMD_RPD:
        f->state = FM_IGNORE;
        return 0U;
    case FLASH_CMD_WREN:
        f->wel = !f->write_protect;
        f->state = FM_IGNORE;
        return 0U;
    case FLASH_CMD_WRDI:
        f->wel = false;
        f->state = FM_IGNORE;
        return 0U;
    case FLASH_CMD_RDID:
        f->state = FM_ID;
        f->id_index = 0U;
        return 0xEFU;
    case FLASH_CMD_READ:
    case FLASH_CMD_FAST:
    case FLASH_CMD_PP:
    case FLASH_CMD_SE:
    case FLASH_CMD_BE32:
    case FLASH_CMD_BE64:
        f->state = FM_ADDR;
        f->addr_bytes = 0U;
        f->addr = 0U;
        return 0U;
    case FLASH_CMD_CE:
    case FLASH_CMD_CE2:
        if (!f->wel) {
            f->rejected_no_wel++;
            f->state = FM_IGNORE;
        } else {
            f->pending_commit = true;
            f->state = FM_IGNORE;
        }
        return 0U;
    default:
        f->state = FM_IGNORE;
        return 0U;
    }
}

static uint8_t on_transfer(void *ctx, uint8_t byte) {
    flash_model_t *f = (flash_model_t *)ctx;
    switch (f->state) {
    case FM_CMD:
        return on_command(f, byte);
    case FM_ADDR:
        f->addr = (f->addr << 8U) | byte;
        f->addr_bytes++;
        if (f->addr_bytes < 3U) {
            return 0U;
        }
        f->addr %= FLASH_SIZE;
        if (f->cmd == FLASH_CMD_READ) {
            f->state = FM_READ_DATA;
            return f->mem[f->addr];
        }
        if (f->cmd == FLASH_CMD_FAST) {
            f->state = FM_FAST_DUMMY; /* one dummy byte before the data */
            return 0U;
        }
        if (!f->wel) {
            f->rejected_no_wel++;
            f->state = FM_IGNORE;
            return 0U;
        }
        f->state = (f->cmd == FLASH_CMD_PP) ? FM_PROGRAM_DATA : FM_IGNORE;
        f->pending_commit = true;
        return 0U;
    case FM_FAST_DUMMY:
        f->state = FM_READ_DATA;
        return f->mem[f->addr];
    case FM_STATUS2:
        return 0U;
    case FM_READ_DATA:
        f->addr = (f->addr + 1U) % FLASH_SIZE;
        return f->mem[f->addr];
    case FM_PROGRAM_DATA:
        if (f->page_len < FLASH_PAGE) {
            f->page_buf[f->page_len] = byte;
            f->page_len++;
        }
        return 0U;
    case FM_STATUS:
        return status(f);
    case FM_ID: {
        static const uint8_t id[3] = {0xEF, 0x40, 0x15};
        f->id_index++;
        return (f->id_index < 3U) ? id[f->id_index] : 0U;
    }
    case FM_IGNORE:
    default:
        return 0U;
    }
}

/* Program and erase happen when chip select goes high. */
static void on_deselect(void *ctx) {
    flash_model_t *f = (flash_model_t *)ctx;
    if (!f->pending_commit) {
        return;
    }
    f->pending_commit = false;
    if (f->cmd == FLASH_CMD_PD) {
        f->powered_down = true;
        return;
    }
    if (f->cmd == FLASH_CMD_RPD) {
        f->powered_down = false;
        return;
    }
    if (f->cmd == FLASH_CMD_PP) {
        if (f->page_len == 0U) {
            return;
        }
        const uint32_t page_start = f->addr & ~(FLASH_PAGE - 1U);
        uint32_t offset = f->addr & (FLASH_PAGE - 1U);
        for (uint16_t i = 0; i < f->page_len; i++) {
            f->mem[page_start + offset] = (uint8_t)(f->mem[page_start + offset] & f->page_buf[i]);
            offset = (offset + 1U) & (FLASH_PAGE - 1U); /* wraps inside the page */
        }
        f->programs++;
        start_busy(f, f->program_polls);
    } else if (f->cmd == FLASH_CMD_SE) {
        const uint32_t start = f->addr & ~(FLASH_SECTOR - 1U);
        memset(&f->mem[start], 0xFF, FLASH_SECTOR);
        f->erases++;
        start_busy(f, f->erase_polls);
    } else if (f->cmd == FLASH_CMD_BE32 || f->cmd == FLASH_CMD_BE64) {
        const uint32_t size = (f->cmd == FLASH_CMD_BE32) ? FLASH_BLOCK32 : FLASH_BLOCK64;
        memset(&f->mem[f->addr & ~(size - 1U)], 0xFF, size); /* low address bits are ignored */
        f->erases++;
        start_busy(f, (uint8_t)(f->erase_polls * ((size == FLASH_BLOCK32) ? 2U : 3U)));
    } else if (f->cmd == FLASH_CMD_CE || f->cmd == FLASH_CMD_CE2) {
        memset(f->mem, 0xFF, sizeof(f->mem));
        f->erases++;
        start_busy(f, (uint8_t)(f->erase_polls * 4U));
    }
}

static const spi_slave_ops_t k_ops = {on_select, on_transfer, on_deselect};

const spi_slave_ops_t *flash_model_ops(void) {
    return &k_ops;
}
