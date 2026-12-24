# canlite on FreeRTOS, on an emulated Cortex-M3

The canlite library running as bare-metal firmware: FreeRTOS, our own startup code and linker script, three tasks, a queue, a UART interrupt and a text console.

**It runs in QEMU only** (machine `mps2-an385`, an emulated Arm Cortex-M3). No microcontroller has run it, and no voltage has moved on any wire.

## The picture

```
QEMU's TMP105 temperature sensor
      | I2C, bit-banged             i2c_sbcon.c  +  drivers/temp_sensor.c
  sensor task (prio 2, every 500 ms)
      |
      v  can_queue (8 messages)
  can task (prio 1) ---> canlite CAN bus model: node A sends, node B receives
      ^                                          (also ISO-TP between them)
      |  can_queue
  console task (prio 3)
      ^  rx queue (64 bytes)
  UART0 receive interrupt <--- what you type
```

One rule: **one task owns each thing.** Only the sensor task touches I2C. Only the CAN task touches the bus. Everyone else sends it a message. So there are no locks around either. The one mutex guards the UART, so two tasks cannot mix a line.

## What is emulated and what is not

| Part | What it is here |
|---|---|
| CPU, interrupts, SysTick | QEMU's model of a Cortex-M3 |
| UART | QEMU's model of the Arm CMSDK UART |
| I2C controller and sensor | QEMU's SBCon registers and QEMU's `tmp105` device. We did not write either, so it is a fair check of the driver |
| CAN | canlite's own bus simulator, running inside the firmware. This machine has no CAN controller, so there is no CAN register code |
| SPI | Not used by the firmware. The host tests cover it |

## Run it

Needs `arm-none-eabi-gcc` with newlib, `qemu-system-arm`, `gdb-multiarch`, `python3`. On Ubuntu:

```sh
sudo apt-get install gcc-arm-none-eabi libnewlib-arm-none-eabi qemu-system-arm gdb-multiarch
tools/fetch-freertos.sh    # FreeRTOS V11.3.3 from its official repository, checked by commit
make rtos                  # build
make rtos-run              # console on your terminal, Ctrl-A then x to stop
make rtos-test             # 13 tests in QEMU
```

## Console commands

| Command | What it shows |
|---|---|
| `temp` | The temperature node B last got over CAN, and how old it is |
| `can` | Frames sent and received, error counter, node state |
| `isotp` | 40 bytes from node A to B: 7 CAN frames |
| `canfault` | Damages the next 32 frames. Node A goes bus-off |
| `recover` | Brings node A back |
| `stats` | Uptime, interrupts, dropped bytes, unused stack per task |
| `selftest` | Checks that startup copied `.data` and cleared `.bss` |
| `fault` | Writes to an empty address, to practise reading a hard fault |

To change the temperature while it runs, press Ctrl-A then c for QEMU's monitor, type
`qom-set /machine/peripheral/sensor temperature 23500` (milli-degrees), and press Ctrl-A then c to go back.

## The bootloader: emulated Cortex-M3, CAN frames over a UART

`firmware/boot/` holds a bootloader and what the firmware needs to be an updatable image. The logic is in `boot/` and is the same code that the host tests run. This is not an STM32F4 bootloader: it was never joined to the driver in `drivers/bxcan.c`.

```sh
make boot         # bootloader.elf and four images: versions 1, 2, 3 and a version 2 that hangs
make boot-test    # update tests in QEMU, with the power cut in every flash step
make boot-test BOOT_TEST_ARGS="--stride 8"    # quick: every 8th step, and all steps around the switch
```

| Part | Where |
|---|---|
| Bootloader code (6,580 bytes, gcc 13.2 in CI) | 0x00000000 |
| The running firmware, copied from its slot | 0x20000000 |
| Bootloader RAM | 0x20200000 |
| Mailbox: a few words that survive a reset | 0x203FFF00 |
| Flash: two records, two slots of 128 KiB | 0x21000000 (a RAM block of this machine, backed by a file) |

UART0 is the console. UART1 carries CAN frames as slcan text, because this machine has no CAN controller. The updatable firmware has two more console commands: `version`, and `update`, which restarts into the bootloader.

## From reset to the first task

1. The CPU reads two words at address 0: the stack pointer (`_estack`) and the address of `Reset_Handler`.
2. `Reset_Handler` copies `.data` from flash to RAM and zeroes `.bss`, then calls `main`.
3. `main` sets up the UART and its interrupt, creates the queues and the three tasks (all static memory).
4. `vTaskStartScheduler` starts SysTick (1 ms) and switches to the highest-priority task.

Files, in reading order: `mps2_an385.ld`, `startup.c`, `machine_regs.h`, `uart.c`, `main.c`, `i2c_sbcon.c`, `FreeRTOSConfig.h`. Then [DEBUGGING.md](DEBUGGING.md).

## Numbers

Built with gcc 14.2 at `-Og`: 19,224 bytes of code and constants, 32,936 bytes of zeroed RAM, of which the three task stacks are 16 KiB and the CAN bus model about 14 KiB.

## Known weak points

- The CAN bus model is a test tool, not a driver. One step of it uses 7.4 KB of stack. A real chip has a CAN controller and would not need this code.
- The stack overflow check does not catch everything. With the CAN task cut to 1,024 words, nothing was reported: the big frame is only partly written, so it jumped over the guard bytes and silently ate the console task's stack (`stats` showed console free words drop from about 470 to 77). Size stacks from `-fstack-usage` numbers (`build/rtos/*/*.su`), not only from the high-water mark. An MPU guard region would catch this.
- The I2C "driver" has no timing delays and no clock stretching. QEMU does not care; a physical bus would.
- The I2C HAL finishes the whole transfer inside `submit`, so the sensor task is busy-waiting during it. With an I2C peripheral you would start the transfer and sleep until its interrupt.
- UART transmit busy-waits.
- No watchdog, no low-power sleep, no MPU.
- QEMU does not model instruction timing, so nothing here says anything about real-time deadlines.
- QEMU's sensor is a TMP105, whose config register is 1 byte. The driver was written for the TMP102 (2 bytes). Its read-back check would fail, so `ts_init_config8` was added.
