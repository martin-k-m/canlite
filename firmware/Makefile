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

# --- The bootloader, and the firmware as images it can install (firmware/boot/) ---
#
# Versions 1, 2 and 3 are the same firmware with another version number. 2-hang never
# starts working, to test the way back.

.PHONY: boot boot-test
.SECONDARY:
BOOT_ELF := $(OUT)/bootloader.elf
IMAGES := $(OUT)/app-1.bin $(OUT)/app-2.bin $(OUT)/app-3.bin $(OUT)/app-2-hang.bin
BOOT_INC := $(INC) -Iboot
BOOT_CORE := boot/boot_state.c models/nor_model.c firmware/boot/flash_port.c
BOOT_SRC := firmware/boot/bootloader.c boot/boot_update.c $(BOOT_CORE) src/isotp.c src/can.c src/status.c
BOOT_HEADERS := $(HEADERS) $(wildcard boot/*.h firmware/boot/*.h)
BOOT_LDFLAGS := $(CPU) -nostartfiles --specs=nano.specs --specs=nosys.specs -Wl,--gc-sections \
                -Wl,--no-warn-rwx-segments

$(BOOT_ELF): $(BOOT_SRC) $(BOOT_HEADERS) firmware/boot/bootloader.ld
	@mkdir -p $(OUT)
	$(CROSS)gcc $(CFLAGS) $(WARN) $(BOOT_INC) $(BOOT_LDFLAGS) -Tfirmware/boot/bootloader.ld $(BOOT_SRC) -o $@

APP_REST := $(filter-out $(OUT)/firmware/main.o,$(APP_OBJ)) $(RTOS_OBJ)
APP_VERSION = $(firstword $(subst -, ,$*))

$(OUT)/app-%.elf: firmware/main.c firmware/boot/app.c $(BOOT_CORE) $(APP_REST) $(BOOT_HEADERS) firmware/boot/app.ld
	$(CROSS)gcc $(CFLAGS) $(WARN) $(BOOT_INC) -DFW_UPDATABLE=1 -DFW_VERSION=$(APP_VERSION)U \
	  -DFW_HANG=$(if $(findstring hang,$*),1,0) $(BOOT_LDFLAGS) -Tfirmware/boot/app.ld \
	  firmware/main.c firmware/boot/app.c $(BOOT_CORE) $(APP_REST) -o $@

$(OUT)/app-%.bin: $(OUT)/app-%.elf
	$(CROSS)objcopy -O binary $< $@

boot: $(BOOT_ELF) $(IMAGES)
	$(CROSS)size $(BOOT_ELF) $(OUT)/app-1.elf

boot-test: boot
	python3 tools/boot_qemu.py --qemu "$(QEMU)" --bootloader $(BOOT_ELF) --images $(OUT) $(BOOT_TEST_ARGS)
