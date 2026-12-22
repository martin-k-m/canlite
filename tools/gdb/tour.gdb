# The debugging walkthrough of firmware/DEBUGGING.md as one script.
# The CPU is stopped at reset when gdb connects (QEMU was started with -S).
set pagination off

# 1. Before any instruction: what the CPU loaded from the vector table.
printf "first stack pointer %#x\n", *(unsigned int *)0
info symbol *(unsigned int *)4

# 2. Startup code has run by the time we reach main.
break main
continue
printf "data_check %#x\n", data_check

# 3. A key press arrives: we stop inside the interrupt.
break UART0_RX_Handler
continue
printf "exception number %d\n", $xpsr & 0x1ff
printf "EXC_RETURN %#x\n", $lr
backtrace
delete

# 4. The console task has the whole line.
break run_command
continue
printf "running task \"%s\"\n", pxCurrentTCB->pcTaskName
printf "command \"%s\"\n", cmd
backtrace
delete

# 5. Type "fault": the firmware writes to an address with nothing behind it.
break hardfault_report
continue
printf "stacked pc %#x\n", frame[6]
info symbol frame[6]
info line *frame[6]
printf "CFSR %#x BFAR %#x\n", *(unsigned *)0xE000ED28, *(unsigned *)0xE000ED38
