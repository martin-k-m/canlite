# bxCAN firmware for an STM32F405/407/446 board. Run from the repository root: make bxcan-fw
CROSS ?= arm-none-eabi-
OUT ?= build/stm32f4
DIR := firmware/stm32f4
CFLAGS := -mcpu=cortex-m4 -mthumb -mfloat-abi=soft -std=gnu11 -O2 -g3 -ffreestanding \
          -ffunction-sections -fdata-sections -fno-common \
          -Wall -Wextra -Werror -Wshadow -Wundef $(EXTRA)
INC := -Iinclude -Idrivers -I$(DIR)
LDFLAGS := -nostartfiles --specs=nano.specs --specs=nosys.specs -T$(DIR)/stm32f4.ld -Wl,--gc-sections
SRC := $(DIR)/startup.c $(DIR)/board.c $(DIR)/main.c drivers/bxcan.c drivers/bxcan_isotp.c \
       src/isotp.c src/can.c src/status.c
HDR := $(wildcard $(DIR)/*.h drivers/bxcan*.h include/canlite/*.h)

all: $(OUT)/tester.elf $(OUT)/ecu.elf $(OUT)/tester.bin $(OUT)/ecu.bin
	$(CROSS)size $(OUT)/tester.elf $(OUT)/ecu.elf

$(OUT)/tester.elf: ROLE := 1
$(OUT)/ecu.elf: ROLE := 0
$(OUT)/%.elf: $(SRC) $(HDR) $(DIR)/stm32f4.ld
	@mkdir -p $(OUT)
	$(CROSS)gcc $(CFLAGS) $(INC) -DNODE_TESTER=$(ROLE) $(LDFLAGS) $(SRC) -o $@

$(OUT)/%.bin: $(OUT)/%.elf
	$(CROSS)objcopy -O binary $< $@

.PHONY: all
