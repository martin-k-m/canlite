/* A simulated SPI NOR flash, 16 KiB, with the usual 25-series command set:
 *   0x9F  read JEDEC id   -> EF 40 15 (the id of a W25Q16-class part)
 *   0x05  read status     -> bit 0 WIP (busy), bit 1 WEL (write enabled)
 *   0x06  write enable    0x04 write disable
 *   0x03  read            3 address bytes, then data for as long as CS stays low
 *   0x02  page program    3 address bytes, then up to 256 data bytes
 *   0x20  sector erase    4 KiB, 3 address bytes
 *   0xC7  chip erase
 * Rules that make flash different from RAM, all modelled:
 *   - programming can only turn 1 bits into 0 (the result is old AND new)
 *   - erase turns a whole sector back to 0xFF
 *   - program and erase need a write enable first, and run when CS goes high
 *   - while busy (WIP = 1) every command except read status is ignored
 *   - a page program that runs past the end of a page wraps to its start
 * Busy time is counted in status reads, not in microseconds: a program takes 2
 * status reads to finish and a sector erase 5. A simplified model, written from
 * memory of the common command set and not checked against a datasheet.
 */
#ifndef CANLITE_FLASH_MODEL_H
#define CANLITE_FLASH_MODEL_H

#include <stdbool.h>
#include <stdint.h>

#include "canlite/spi.h"

#define FLASH_SIZE 16384U
#define FLASH_PAGE 256U
#define FLASH_SECTOR 4096U

#define FLASH_CMD_RDID 0x9FU
#define FLASH_CMD_RDSR 0x05U
#define FLASH_CMD_WREN 0x06U
#define FLASH_CMD_WRDI 0x04U
#define FLASH_CMD_READ 0x03U
#define FLASH_CMD_PP 0x02U
#define FLASH_CMD_SE 0x20U
#define FLASH_CMD_CE 0xC7U

#define FLASH_SR_WIP 0x01U
#define FLASH_SR_WEL 0x02U

typedef enum {
    FM_CMD = 0,
    FM_ADDR,
    FM_READ_DATA,
    FM_PROGRAM_DATA,
    FM_STATUS,
    FM_ID,
    FM_IGNORE
} flash_model_state_t;

typedef struct {
    uint8_t mem[FLASH_SIZE];
    flash_model_state_t state;
    uint8_t cmd;
    uint8_t addr_bytes;
    uint32_t addr;
    uint8_t page_buf[FLASH_PAGE];
    uint16_t page_len;
    uint8_t id_index;
    bool wel;
    bool wip;
    uint8_t polls_left;
    uint8_t program_polls; /* status reads a page program takes (default 2) */
    uint8_t erase_polls;   /* status reads an erase takes (default 5) */
    bool pending_commit;   /* a program or erase waits for CS to rise */
    bool write_protect;    /* fault injection: write enable never sets WEL */
    /* statistics for tests */
    uint32_t ignored_while_busy;
    uint32_t rejected_no_wel;
    uint32_t programs;
    uint32_t erases;
} flash_model_t;

void flash_model_init(flash_model_t *f);
const spi_slave_ops_t *flash_model_ops(void);

#endif
