/* The registers this firmware touches, written out by hand. These are the
 * addresses of QEMU's mps2-an385 machine (Arm application note AN385).
 * A register is just a memory address you read and write through a volatile
 * pointer, so the compiler may not skip or reorder the access.
 */
#ifndef MACHINE_REGS_H
#define MACHINE_REGS_H

#include <stdint.h>

#define REG32(addr) (*(volatile uint32_t *)(uintptr_t)(addr))

#define CPU_HZ 25000000U

/* UART0: an Arm CMSDK APB UART. */
#define UART0_BASE 0x40004000U
#define UART_DATA REG32(UART0_BASE + 0x00U)
#define UART_STATE REG32(UART0_BASE + 0x04U)
#define UART_CTRL REG32(UART0_BASE + 0x08U)
#define UART_INTCLEAR REG32(UART0_BASE + 0x0CU)
#define UART_BAUDDIV REG32(UART0_BASE + 0x10U)
#define UART_STATE_TXFULL 0x01U
#define UART_STATE_RXFULL 0x02U
#define UART_CTRL_TXEN 0x01U
#define UART_CTRL_RXEN 0x02U
#define UART_CTRL_RXIRQEN 0x08U
#define UART_INT_RX 0x02U
#define UART0_RX_IRQ 0

/* NVIC: the interrupt controller inside the Cortex-M. */
#define NVIC_ISER0 REG32(0xE000E100U)
#define NVIC_IPR(irq) (*(volatile uint8_t *)(uintptr_t)(0xE000E400U + (uint32_t)(irq)))

/* System control block: why did we fault? */
#define SCB_CFSR REG32(0xE000ED28U)
#define SCB_BFAR REG32(0xE000ED38U)

/* The I2C controller QEMU's sensor hangs on (Arm SBCon two-wire interface).
 * It is only two wires with set and clear registers: software makes the
 * protocol ("bit-banging"). */
#define SBCON_BASE 0x4002A000U
#define SBCON_CONTROL REG32(SBCON_BASE + 0x00U)  /* read: line levels, write: release */
#define SBCON_CONTROLC REG32(SBCON_BASE + 0x04U) /* write: drive low */
#define SBCON_SCL 0x01U
#define SBCON_SDA 0x02U

#endif
