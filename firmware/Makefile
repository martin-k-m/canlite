# The FreeRTOS firmware for QEMU's mps2-an385 (emulated Cortex-M3).
# Run from the repository root: make rtos, rtos-run, rtos-test, rtos-gdb-server, rtos-gdb.
#
# Needs: arm-none-eabi-gcc with newlib, qemu-system-arm, gdb-multiarch, python3,
# and the FreeRTOS kernel (tools/fetch-freertos.sh puts it in third_party/).

FREERTOS_DIR ?= third_party/FreeRTOS-Kernel
CROSS ?= arm-none-eabi-
QEMU ?= qemu-system-arm
GDB ?= gdb-multiarch
OUT := build/rtos
ELF := $(OUT)/canlite-rtos.elf

CPU := -mcpu=cortex-m3 -mthumb
CFLAGS := $(CPU) -std=gnu11 -Og -g3 -ffreestanding -ffunction-sections -fdata-sections \
          -fno-common -fstack-usage
# Our code is held to strict warnings. The kernel is compiled as it ships.
WARN := -Wall -Wextra -Werror -Wshadow -Wundef
INC := -Ifirmware -Iinclude -Idrivers -Imodels \
       -I$(FREERTOS_DIR)/include -I$(FREERTOS_DIR)/portable/GCC/ARM_CM3
# nano: the small C library. nostartfiles: our startup.c replaces the toolchain's.
LDFLAGS := $(CPU) -nostartfiles --specs=nano.specs --specs=nosys.specs \
           -Tfirmware/mps2_an385.ld -Wl,--gc-sections -Wl,-Map=$(OUT)/canlite-rtos.map

APP_SRC := firmware/startup.c firmware/main.c firmware/uart.c firmware/i2c_sbcon.c
# The same files the host tests use. No change for the target.
LIB_SRC := src/can.c src/can_bus.c src/isotp.c src/status.c drivers/temp_sensor.c
RTOS_SRC := $(FREERTOS_DIR)/tasks.c $(FREERTOS_DIR)/queue.c $(FREERTOS_DIR)/list.c \
            $(FREERTOS_DIR)/portable/GCC/ARM_CM3/port.c

APP_OBJ := $(APP_SRC:%.c=$(OUT)/%.o) $(LIB_SRC:%.c=$(OUT)/%.o)
RTOS_OBJ := $(RTOS_SRC:$(FREERTOS_DIR)/%.c=$(OUT)/kernel/%.o)
HEADERS := $(wildcard firmware/*.h include/canlite/*.h drivers/*.h models/*.h)

# -M the machine, -kernel our ELF, -device the simulated sensor on its I2C bus.
QEMU_FLAGS := -M mps2-an385 -kernel $(ELF) -device tmp105,address=0x48,id=sensor \
              -display none -monitor none

.PHONY: rtos run test gdb-server gdb size check-kernel

rtos: $(ELF) size

check-kernel:
	@test -f $(FREERTOS_DIR)/tasks.c || { echo "no FreeRTOS in $(FREERTOS_DIR): run tools/fetch-freertos.sh"; exit 1; }

$(OUT)/%.o: %.c $(HEADERS) | check-kernel
	@mkdir -p $(dir $@)
	$(CROSS)gcc $(CFLAGS) $(WARN) $(INC) -c $< -o $@

$(OUT)/kernel/%.o: $(FREERTOS_DIR)/%.c firmware/FreeRTOSConfig.h | check-kernel
	@mkdir -p $(dir $@)
	$(CROSS)gcc $(CFLAGS) $(INC) -c $< -o $@

$(ELF): $(APP_OBJ) $(RTOS_OBJ) firmware/mps2_an385.ld
	$(CROSS)gcc $(LDFLAGS) $(APP_OBJ) $(RTOS_OBJ) -o $@

size: $(ELF)
	$(CROSS)size $(ELF)

# The console and QEMU's monitor share the terminal: Ctrl-A then c switches
# between them, Ctrl-A then x ends QEMU.
run: $(ELF)
	$(QEMU) $(QEMU_FLAGS) -serial mon:stdio

test: $(ELF)
	python3 tools/qemu_test.py --qemu "$(QEMU)" --elf $(ELF) --cross "$(CROSS)" --gdb "$(GDB)"

# Two terminals: gdb-server starts the CPU halted (-S) and waits on port 1234.
gdb-server: $(ELF)
	$(QEMU) $(QEMU_FLAGS) -serial stdio -gdb tcp:127.0.0.1:1234 -S

gdb: $(ELF)
	$(GDB) -q $(ELF) -ex 'target remote 127.0.0.1:1234'
