/* Registers of the bxCAN controller in STM32F405/407/415/417/42x/43x/446 chips.
 *
 * Where each block comes from:
 *   Offsets and bit positions: ST's CMSIS header stm32f407xx.h, release v2.6.12
 *     (CAN_TypeDef and the CAN_xxx_Msk macros). `make bxcan-regs-check` compiles this
 *     file against that header and compares every offset and every bit used here.
 *   Behaviour (who sets a bit, who clears it, when it may be written): read in the
 *     bxCAN chapter of ST's RM0351 Rev 3 (STM32L4x6), sections 42.4, 42.7 and 42.9.
 *     It describes the same peripheral as RM0090, but it is NOT the F4 manual. The RM0090
 *     text itself could not be opened here, only its page titles (bxCAN is on
 *     its pages 1077 to 1124). Compare before trusting this on a board.
 *
 * STM32F401 and F411 have no CAN controller. STM32G4, H7 and others have FDCAN,
 * which is a different peripheral.
 */
#ifndef CANLITE_BXCAN_REGS_H
#define CANLITE_BXCAN_REGS_H

#include <stddef.h>
#include <stdint.h>

#define BXCAN_MAILBOXES 3U
#define BXCAN_FIFO_DEPTH 3U
#define BXCAN_BANKS 28U /* shared by CAN1 and CAN2, and only reachable through CAN1 */

typedef struct {
    volatile uint32_t TIR;  /* identifier, IDE, RTR and the "send it" bit TXRQ */
    volatile uint32_t TDTR; /* length */
    volatile uint32_t TDLR; /* data bytes 0..3, byte 0 in the low bits */
    volatile uint32_t TDHR; /* data bytes 4..7 */
} bxcan_tx_mailbox_t;

typedef struct {
    volatile uint32_t RIR;
    volatile uint32_t RDTR;
    volatile uint32_t RDLR;
    volatile uint32_t RDHR;
} bxcan_rx_mailbox_t;

typedef struct {
    volatile uint32_t FR1;
    volatile uint32_t FR2;
} bxcan_bank_t;

typedef struct {
    volatile uint32_t MCR;  /* 0x000 master control */
    volatile uint32_t MSR;  /* 0x004 master status */
    volatile uint32_t TSR;  /* 0x008 transmit status */
    volatile uint32_t RF0R; /* 0x00C receive FIFO 0 */
    volatile uint32_t RF1R; /* 0x010 receive FIFO 1 */
    volatile uint32_t IER;  /* 0x014 interrupt enable */
    volatile uint32_t ESR;  /* 0x018 error status */
    volatile uint32_t BTR;  /* 0x01C bit timing, only accessible in init mode */
    uint32_t reserved0[88];
    bxcan_tx_mailbox_t TX[3]; /* 0x180 */
    bxcan_rx_mailbox_t RX[2]; /* 0x1B0 output mailbox of each receive FIFO */
    uint32_t reserved1[12];
    volatile uint32_t FMR;  /* 0x200 filter master */
    volatile uint32_t FM1R; /* 0x204 filter mode: 0 mask, 1 list */
    uint32_t reserved2;
    volatile uint32_t FS1R; /* 0x20C filter scale: 1 = one 32-bit filter */
    uint32_t reserved3;
    volatile uint32_t FFA1R; /* 0x214 which FIFO a bank feeds */
    uint32_t reserved4;
    volatile uint32_t FA1R; /* 0x21C bank active */
    uint32_t reserved5[8];
    bxcan_bank_t BANK[28]; /* 0x240 */
} bxcan_regs_t;

_Static_assert(offsetof(bxcan_regs_t, BTR) == 0x01C, "BTR");
_Static_assert(offsetof(bxcan_regs_t, TX) == 0x180, "TX");
_Static_assert(offsetof(bxcan_regs_t, RX) == 0x1B0, "RX");
_Static_assert(offsetof(bxcan_regs_t, FMR) == 0x200, "FMR");
_Static_assert(offsetof(bxcan_regs_t, FS1R) == 0x20C, "FS1R");
_Static_assert(offsetof(bxcan_regs_t, FFA1R) == 0x214, "FFA1R");
_Static_assert(offsetof(bxcan_regs_t, FA1R) == 0x21C, "FA1R");
_Static_assert(offsetof(bxcan_regs_t, BANK) == 0x240, "BANK");
_Static_assert(sizeof(bxcan_regs_t) == 0x320, "size");

/* MCR */
#define BXCAN_MCR_INRQ (1U << 0U)  /* ask for init mode */
#define BXCAN_MCR_SLEEP (1U << 1U) /* set after reset */
#define BXCAN_MCR_TXFP (1U << 2U)  /* 1: mailboxes go in request order, 0: by identifier */
#define BXCAN_MCR_RFLM (1U << 3U)  /* 1: a full FIFO refuses, 0: it overwrites its newest */
#define BXCAN_MCR_NART (1U << 4U)  /* 1: no automatic retransmission */
#define BXCAN_MCR_ABOM (1U << 6U)  /* 1: hardware starts bus-off recovery by itself */
#define BXCAN_MCR_DBF (1U << 16U)  /* freeze while a debugger halts the core */

/* MSR. ERRI, WKUI, SLAKI: write 1 to clear. INAK, SLAK: read only. */
#define BXCAN_MSR_INAK (1U << 0U)
#define BXCAN_MSR_SLAK (1U << 1U)
#define BXCAN_MSR_ERRI (1U << 2U)
#define BXCAN_MSR_WKUI (1U << 3U)
#define BXCAN_MSR_SLAKI (1U << 4U)

/* TSR, for mailbox m. RQCP: write 1 to clear, and that clears TXOK, ALST and TERR too.
 * ABRQ: software sets it, hardware clears it. */
#define BXCAN_TSR_RQCP(m) (1U << (8U * (m)))
#define BXCAN_TSR_TXOK(m) (2U << (8U * (m)))
#define BXCAN_TSR_ALST(m) (4U << (8U * (m)))
#define BXCAN_TSR_TERR(m) (8U << (8U * (m)))
#define BXCAN_TSR_ABRQ(m) (0x80U << (8U * (m)))
#define BXCAN_TSR_TME(m) (1U << (26U + (m)))

/* RF0R and RF1R. FULL and FOVR: write 1 to clear. RFOM: software sets it to drop the
 * oldest message, hardware clears it when the next one is in the output mailbox. */
#define BXCAN_RFR_FMP 3U
#define BXCAN_RFR_FULL (1U << 3U)
#define BXCAN_RFR_FOVR (1U << 4U)
#define BXCAN_RFR_RFOM (1U << 5U)

/* IER */
#define BXCAN_IER_TMEIE (1U << 0U)
#define BXCAN_IER_FMPIE0 (1U << 1U)
#define BXCAN_IER_FOVIE0 (1U << 3U)
#define BXCAN_IER_EWGIE (1U << 8U)
#define BXCAN_IER_EPVIE (1U << 9U)
#define BXCAN_IER_BOFIE (1U << 10U)
#define BXCAN_IER_ERRIE (1U << 15U)

/* ESR */
#define BXCAN_ESR_EWGF (1U << 0U) /* a counter is at 96 or more */
#define BXCAN_ESR_EPVF (1U << 1U) /* a counter is above 127 */
#define BXCAN_ESR_BOFF (1U << 2U) /* TEC went above 255 */
#define BXCAN_ESR_LEC_POS 4U
#define BXCAN_ESR_LEC_MASK 7U
#define BXCAN_ESR_TEC_POS 16U
#define BXCAN_ESR_REC_POS 24U

/* BTR. Every field holds the value minus one. */
#define BXCAN_BTR_BRP_POS 0U
#define BXCAN_BTR_TS1_POS 16U
#define BXCAN_BTR_TS2_POS 20U
#define BXCAN_BTR_SJW_POS 24U
#define BXCAN_BTR_LBKM (1U << 30U)
#define BXCAN_BTR_SILM (1U << 31U)

/* TIR and RIR, and a 32-bit filter register has the same layout (bit 0 unused). The filter
 * layout is a figure in the manual, which was not readable; ST's HAL and Renode both use it. */
#define BXCAN_IR_TXRQ (1U << 0U)
#define BXCAN_IR_RTR (1U << 1U)
#define BXCAN_IR_IDE (1U << 2U)
#define BXCAN_IR_EXID_POS 3U /* 29-bit identifier: bits 31..3 */
#define BXCAN_IR_STID_POS 21U

#define BXCAN_DTR_DLC 0xFU
#define BXCAN_FMR_FINIT (1U << 0U)

#endif
