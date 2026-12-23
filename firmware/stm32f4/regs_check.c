/* Compares drivers/bxcan_regs.h and firmware/stm32f4/board_regs.h with ST's own header.
 * tools/bxcan-regs-check.sh fetches that header (pinned version and checksum) and builds
 * this file with it. It checks positions and addresses. It cannot check behaviour. */
#include <stdio.h>

#include "board_regs.h"
#include "bxcan_regs.h"
#include "stm32f407xx.h"

static int checks;
static int bad;

static void same(const char *what, unsigned long long ours, unsigned long long st) {
    checks++;
    if (ours != st) {
        bad++;
        printf("DIFFERENT %s: ours 0x%llX, ST 0x%llX\n", what, ours, st);
    }
}

#define OFFS(ours, st) same(#ours, offsetof(bxcan_regs_t, ours), offsetof(CAN_TypeDef, st))
#define BITS(ours, st) same(#ours, (ours), (st))

int main(void) {
    OFFS(MCR, MCR);
    OFFS(MSR, MSR);
    OFFS(TSR, TSR);
    OFFS(RF0R, RF0R);
    OFFS(RF1R, RF1R);
    OFFS(IER, IER);
    OFFS(ESR, ESR);
    OFFS(BTR, BTR);
    for (unsigned i = 0; i < 3U; i++) {
        OFFS(TX[i].TIR, sTxMailBox[i].TIR);
        OFFS(TX[i].TDTR, sTxMailBox[i].TDTR);
        OFFS(TX[i].TDLR, sTxMailBox[i].TDLR);
        OFFS(TX[i].TDHR, sTxMailBox[i].TDHR);
    }
    for (unsigned i = 0; i < 2U; i++) {
        OFFS(RX[i].RIR, sFIFOMailBox[i].RIR);
        OFFS(RX[i].RDTR, sFIFOMailBox[i].RDTR);
        OFFS(RX[i].RDLR, sFIFOMailBox[i].RDLR);
        OFFS(RX[i].RDHR, sFIFOMailBox[i].RDHR);
    }
    OFFS(FMR, FMR);
    OFFS(FM1R, FM1R);
    OFFS(FS1R, FS1R);
    OFFS(FFA1R, FFA1R);
    OFFS(FA1R, FA1R);
    for (unsigned i = 0; i < BXCAN_BANKS; i++) {
        OFFS(BANK[i].FR1, sFilterRegister[i].FR1);
        OFFS(BANK[i].FR2, sFilterRegister[i].FR2);
    }

    BITS(BXCAN_MCR_INRQ, CAN_MCR_INRQ);
    BITS(BXCAN_MCR_SLEEP, CAN_MCR_SLEEP);
    BITS(BXCAN_MCR_TXFP, CAN_MCR_TXFP);
    BITS(BXCAN_MCR_RFLM, CAN_MCR_RFLM);
    BITS(BXCAN_MCR_NART, CAN_MCR_NART);
    BITS(BXCAN_MCR_ABOM, CAN_MCR_ABOM);
    BITS(BXCAN_MCR_DBF, CAN_MCR_DBF);
    BITS(BXCAN_MSR_INAK, CAN_MSR_INAK);
    BITS(BXCAN_MSR_SLAK, CAN_MSR_SLAK);
    BITS(BXCAN_MSR_ERRI, CAN_MSR_ERRI);
    BITS(BXCAN_MSR_WKUI, CAN_MSR_WKUI);
    BITS(BXCAN_MSR_SLAKI, CAN_MSR_SLAKI);
#define TSR_BITS(m)                                                                                \
    BITS(BXCAN_TSR_RQCP(m), CAN_TSR_RQCP##m);                                                      \
    BITS(BXCAN_TSR_TXOK(m), CAN_TSR_TXOK##m);                                                      \
    BITS(BXCAN_TSR_ALST(m), CAN_TSR_ALST##m);                                                      \
    BITS(BXCAN_TSR_TERR(m), CAN_TSR_TERR##m);                                                      \
    BITS(BXCAN_TSR_ABRQ(m), CAN_TSR_ABRQ##m);                                                      \
    BITS(BXCAN_TSR_TME(m), CAN_TSR_TME##m)
    TSR_BITS(0);
    TSR_BITS(1);
    TSR_BITS(2);
    BITS(BXCAN_RFR_FMP, CAN_RF0R_FMP0);
    BITS(BXCAN_RFR_FULL, CAN_RF0R_FULL0);
    BITS(BXCAN_RFR_FOVR, CAN_RF0R_FOVR0);
    BITS(BXCAN_RFR_RFOM, CAN_RF0R_RFOM0);
    BITS(BXCAN_IER_TMEIE, CAN_IER_TMEIE);
    BITS(BXCAN_IER_FMPIE0, CAN_IER_FMPIE0);
    BITS(BXCAN_IER_FOVIE0, CAN_IER_FOVIE0);
    BITS(BXCAN_IER_EWGIE, CAN_IER_EWGIE);
    BITS(BXCAN_IER_EPVIE, CAN_IER_EPVIE);
    BITS(BXCAN_IER_BOFIE, CAN_IER_BOFIE);
    BITS(BXCAN_IER_ERRIE, CAN_IER_ERRIE);
    BITS(BXCAN_ESR_EWGF, CAN_ESR_EWGF);
    BITS(BXCAN_ESR_EPVF, CAN_ESR_EPVF);
    BITS(BXCAN_ESR_BOFF, CAN_ESR_BOFF);
    BITS(BXCAN_ESR_LEC_MASK << BXCAN_ESR_LEC_POS, CAN_ESR_LEC);
    BITS(0xFFU << BXCAN_ESR_TEC_POS, CAN_ESR_TEC);
    BITS(0xFFU << BXCAN_ESR_REC_POS, CAN_ESR_REC);
    BITS(0x3FFU << BXCAN_BTR_BRP_POS, CAN_BTR_BRP);
    BITS(0xFU << BXCAN_BTR_TS1_POS, CAN_BTR_TS1);
    BITS(0x7U << BXCAN_BTR_TS2_POS, CAN_BTR_TS2);
    BITS(0x3U << BXCAN_BTR_SJW_POS, CAN_BTR_SJW);
    BITS(BXCAN_BTR_LBKM, CAN_BTR_LBKM);
    BITS(BXCAN_BTR_SILM, CAN_BTR_SILM);
    BITS(BXCAN_IR_TXRQ, CAN_TI0R_TXRQ);
    BITS(BXCAN_IR_RTR, CAN_TI0R_RTR);
    BITS(BXCAN_IR_IDE, CAN_TI0R_IDE);
    BITS(0x7FFU << BXCAN_IR_STID_POS, CAN_TI0R_STID);
    BITS(0x3FFFFU << BXCAN_IR_EXID_POS, CAN_TI0R_EXID);
    BITS(BXCAN_IR_RTR, CAN_RI0R_RTR);
    BITS(BXCAN_IR_IDE, CAN_RI0R_IDE);
    BITS(BXCAN_DTR_DLC, CAN_TDT0R_DLC);
    BITS(BXCAN_DTR_DLC, CAN_RDT0R_DLC);
    BITS(BXCAN_FMR_FINIT, CAN_FMR_FINIT);

    BITS(CAN1_ADDR, CAN1_BASE);
    BITS(RCC_ADDR, RCC_BASE);
    BITS(GPIOA_ADDR, GPIOA_BASE);
    BITS(GPIOB_ADDR, GPIOB_BASE);
    BITS(USART2_ADDR, USART2_BASE);
    BITS(IRQ_CAN1_TX, CAN1_TX_IRQn);
    BITS(IRQ_CAN1_RX0, CAN1_RX0_IRQn);
    BITS(IRQ_CAN1_SCE, CAN1_SCE_IRQn);
#define RCC_OFF(ours, st) same(#ours, (ours), offsetof(RCC_TypeDef, st))
    RCC_OFF(RCC_CR_OFF, CR);
    RCC_OFF(RCC_CFGR_OFF, CFGR);
    RCC_OFF(RCC_APB1RSTR_OFF, APB1RSTR);
    RCC_OFF(RCC_AHB1ENR_OFF, AHB1ENR);
    RCC_OFF(RCC_APB1ENR_OFF, APB1ENR);
    BITS(RCC_HSEON, RCC_CR_HSEON);
    BITS(RCC_HSERDY, RCC_CR_HSERDY);
    BITS(RCC_HSEBYP, RCC_CR_HSEBYP);
    BITS(RCC_SW_IS_HSE, RCC_CFGR_SW_HSE);
    BITS(RCC_SWS_IS_HSE, RCC_CFGR_SWS_HSE);
    BITS(RCC_SWS_MASK, RCC_CFGR_SWS);
    BITS(RCC_EN_GPIOA, RCC_AHB1ENR_GPIOAEN);
    BITS(RCC_EN_GPIOB, RCC_AHB1ENR_GPIOBEN);
    BITS(RCC_EN_CAN1, RCC_APB1ENR_CAN1EN);
    BITS(RCC_EN_CAN1, RCC_APB1RSTR_CAN1RST);
    BITS(RCC_EN_USART2, RCC_APB1ENR_USART2EN);
#define PIO_OFF(ours, st) same(#ours, (ours), offsetof(GPIO_TypeDef, st))
    PIO_OFF(GPIO_MODER_OFF, MODER);
    PIO_OFF(GPIO_PUPDR_OFF, PUPDR);
    PIO_OFF(GPIO_AFR_OFF, AFR);
#define UART_OFF(ours, st) same(#ours, (ours), offsetof(USART_TypeDef, st))
    UART_OFF(USART_SR_OFF, SR);
    UART_OFF(USART_DR_OFF, DR);
    UART_OFF(USART_BRR_OFF, BRR);
    UART_OFF(USART_CR1_OFF, CR1);
    BITS(USART_TXE, USART_SR_TXE);
    BITS(USART_UE, USART_CR1_UE);
    BITS(USART_TE, USART_CR1_TE);

    printf("bxcan-regs-check: %d compared with stm32f407xx.h, %d different\n", checks, bad);
    return (bad == 0) ? 0 : 1;
}
