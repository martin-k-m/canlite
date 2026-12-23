# Debugging walkthrough with gdb

About ten minutes. All of this is QEMU: gdb talks to the emulator's built-in debug server, the same way it would talk to a debug probe.

## Start

Terminal 1 (the machine, halted before its first instruction):

```sh
make rtos-gdb-server
```

Terminal 2 (the debugger):

```sh
make rtos-gdb
```

Type gdb commands in terminal 2 and console commands in terminal 1. The outputs below are from a real run; addresses change when the code changes.

## 1. Reset: what the CPU does with no help

```
(gdb) x/2wx 0
0x0 <vectors>:  0x20400000      0x00001015
```

Word 0 is the first stack pointer: the top of RAM. Word 1 is `Reset_Handler` at `0x1014`, plus 1. The low bit means "Thumb code", which is all a Cortex-M runs.

## 2. Startup has run by the time you reach main

```
(gdb) break main
(gdb) continue
(gdb) p/x data_check
$1 = 0x12345678
```

`data_check` lives in RAM. Its value was stored in flash, and `Reset_Handler` copied it.

## 3. Catch the interrupt

```
(gdb) break UART0_RX_Handler
(gdb) continue
```

Now press one key in terminal 1.

```
(gdb) p $xpsr & 0x1ff
$2 = 16
(gdb) p/x $lr
$3 = 0xfffffffd
(gdb) bt
#0  UART0_RX_Handler () at firmware/uart.c:38
#1  <signal handler called>
#2  console_task (arg=0x0) at firmware/main.c:384
```

- Exception 16 is the first chip interrupt, IRQ 0: UART receive.
- `lr` holds no return address inside an interrupt. It holds `0xfffffffd`, which means "go back to thread mode, using the process stack": a task was interrupted.
- Frames below the task function are leftovers from how FreeRTOS builds a new stack. Ignore them.

## 4. The console task has the line

```
(gdb) delete
(gdb) break run_command
(gdb) continue
```

Type `temp` and Enter in terminal 1.

```
(gdb) p cmd
$4 = 0x20000190 <line> "temp"
(gdb) p pxCurrentTCB->pcTaskName
$5 = "console"
```

`pxCurrentTCB` is FreeRTOS's pointer to the running task.

## 5. Watch the sensor and the bus

```
(gdb) delete
(gdb) break send_reading
(gdb) continue
(gdb) p milli_c
(gdb) p bus.node[0].tx_ok
(gdb) p/x bus.node[0].tec
```

It stops within half a second, when the next reading arrives.

## 6. Read a hard fault

```
(gdb) delete
(gdb) break hardfault_report
(gdb) continue
```

Type `fault` in terminal 1.

```
(gdb) p/x frame[6]
$6 = 0x1084
(gdb) info symbol frame[6]
cause_fault + 4 in section .text
(gdb) info line *frame[6]
Line 354 of "firmware/main.c" starts at address 0x1080 <cause_fault> ...
(gdb) p/x *(unsigned *)0xE000ED28
$7 = 0x8200
(gdb) p/x *(unsigned *)0xE000ED38
$8 = 0xcafe0000
```

- `frame` is what the CPU pushed: r0, r1, r2, r3, r12, lr, **pc**, xPSR. So `frame[6]` is the instruction that faulted.
- CFSR `0x8200`: bit 9 is "precise data bus error", bit 15 is "BFAR is valid".
- BFAR is the address that was accessed.

Without gdb the console prints the same numbers, and `arm-none-eabi-addr2line -f -e build/rtos/canlite-rtos.elf 0x1084` names the line.

## A trap met while building this

At first `info line` on a fault address named a line in FreeRTOS that had nothing to do with it. The linker throws away unused functions (`--gc-sections`) but leaves their debug information, parked at address 0, and the code also started near address 0. Moving the code up to `0x1000` in the linker script ended the overlap. `info symbol` uses the symbol table instead and was right all along.

`tools/gdb/tour.gdb` runs these steps by itself, and `make rtos-test` checks its output.
