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

# What the parts cost, with the same flags as the firmware: flash and static RAM per object, the
# RAM of the structs and buffers of this program, and the stack frame of each function.
PARTS := drivers/bxcan.c drivers/bxcan_isotp.c src/isotp.c
sizes: $(OUT)/tester.elf
	@mkdir -p $(OUT)/parts
	@$(CROSS)gcc --version | head -1
	@for f in $(PARTS); do \
	  $(CROSS)gcc $(CFLAGS) $(INC) -fstack-usage -c $$f -o $(OUT)/parts/$$(basename $$f .c).o || exit 1; done
	$(CROSS)size $(OUT)/parts/*.o $(OUT)/tester.elf
	@echo "RAM objects of the tester (bytes, name):"
	@$(CROSS)nm -S --size-sort -t d $(OUT)/tester.elf | awk '$$3 ~ /[bBdD]/ {print $$2 + 0, $$4}'
	@echo "stack frame of each function (bytes, kind, name), without what it calls:"
	@cat $(OUT)/parts/*.su | awk '{n = split($$1, p, ":"); print $$2, $$3, p[1] ":" p[n]}' | sort -rn

# Only the size table, for make demo.
demo-size: $(OUT)/tester.elf
	@mkdir -p $(OUT)/parts
	@$(CROSS)gcc --version | head -1
	@for f in $(PARTS); do \
	  $(CROSS)gcc $(CFLAGS) $(INC) -c $$f -o $(OUT)/parts/$$(basename $$f .c).o || exit 1; done
	@cd $(OUT) && $(CROSS)size parts/bxcan.o parts/bxcan_isotp.o parts/isotp.o tester.elf

.PHONY: all sizes demo-size
