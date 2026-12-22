/* A simulated SPI NOR flash, 128 KiB, with the standard SPI command set of the
 * Winbond W25Q JV family. Opcodes, the status register layout, the page-wrap rule,
 * "WEL clears after program, erase and write disable", "every instruction except
 * read status is ignored while BUSY" and the power-down rule were checked against
 * the W25Q64JV-DTR datasheet, Rev. J, 27 Mar 2018 (sections 6.2, 7.1 and tables
 * 8.1.2). The part is 2 MiB in real life; this model is smaller so tests are fast.
 *   0x9F  read JEDEC id   -> EF 40 15 (W25Q16JV; the id bytes were NOT re-read)
 *   0x05  read status-1   -> bit 0 BUSY, bit 1 WEL (bits 2 to 7 are protect bits, always 0)
 *   0x35  read status-2   -> always 0 here
 *   0x06  write enable    0x04 write disable
 *   0x03  read            3 address bytes, then data for as long as CS stays low
 *   0x0B  fast read       3 address bytes, 1 dummy byte, then data
 *   0x02  page program    3 address bytes, then up to 256 data bytes
 *   0x20  sector erase    4 KiB, 3 address bytes
 *   0x52  block erase     32 KiB      0xD8  block erase 64 KiB
 *   0xC7 and 0x60  chip erase
 *   0xB9  power-down (every instruction is ignored except 0xAB)  0xAB release
 * Rules that make flash different from RAM, all modelled:
 *   - programming can only turn 1 bits into 0 (the result is old AND new)
 *   - erase turns a whole sector back to 0xFF
 *   - program and erase need a write enable first, and run when CS goes high
 *   - while busy (WIP = 1) every command except read status is ignored
 *   - a page program that runs past the end of a page wraps to its start
 * Busy time is counted in status reads, not in microseconds: a program takes 2
 * status reads to finish, a sector erase 5, a 32 KiB block 10, a 64 KiB block 15
 * and a chip erase 20. Only the order matters; the real times are in the datasheet.
 * Not modelled: the write status register instruction and the block protect bits
 * (so no part of the array is ever protected), the individual block locks, the
 * security registers, erase suspend, the unique id, 0x90 and 0xAB ids, dual and
 * quad modes, QPI, reset, the 2 MiB size.
 */
#ifndef CANLITE_FLASH_MODEL_H
#define CANLITE_FLASH_MODEL_H

#include <stdbool.h>
#include <stdint.h>

#include "canlite/spi.h"

#define FLASH_SIZE 131072U
#define FLASH_PAGE 256U
#define FLASH_SECTOR 4096U
#define FLASH_BLOCK32 32768U
#define FLASH_BLOCK64 65536U

#define FLASH_CMD_RDID 0x9FU
#define FLASH_CMD_RDSR 0x05U
#define FLASH_CMD_WREN 0x06U
#define FLASH_CMD_WRDI 0x04U
#define FLASH_CMD_READ 0x03U
#define FLASH_CMD_PP 0x02U
#define FLASH_CMD_SE 0x20U
#define FLASH_CMD_CE 0xC7U
#define FLASH_CMD_CE2 0x60U
#define FLASH_CMD_FAST 0x0BU
#define FLASH_CMD_BE32 0x52U
#define FLASH_CMD_BE64 0xD8U
#define FLASH_CMD_RDSR2 0x35U
#define FLASH_CMD_PD 0xB9U
#define FLASH_CMD_RPD 0xABU

#define FLASH_SR_WIP 0x01U
#define FLASH_SR_WEL 0x02U

typedef enum {
    FM_CMD = 0,
    FM_ADDR,
    FM_READ_DATA,
    FM_PROGRAM_DATA,
    FM_STATUS,
    FM_STATUS2,
    FM_FAST_DUMMY,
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
    bool powered_down;     /* after 0xB9, until 0xAB */
    /* statistics for tests */
    uint32_t ignored_while_busy;
    uint32_t rejected_no_wel;
    uint32_t programs;
    uint32_t erases;
} flash_model_t;

void flash_model_init(flash_model_t *f);
const spi_slave_ops_t *flash_model_ops(void);

#endif
