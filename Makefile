# canlite: build, test and lint. Plain make, no generated files.
#
#   make test        build with ASan + UBSan and run every test
#   make lint        cppcheck, clang-tidy, clang-format check
#   make nomalloc    prove the library never links malloc, free or friends
#   make fuzz-replay run the recorded fuzz corpus through the decoder
#   make fuzz        libFuzzer (needs clang) for 60 seconds
#   make busoff-check  bus-off recovery times against a model written from the spec
#   make rta         CAN response time bounds against the simulated bus
#   make boot-check  cut the power at every step of a firmware update
#   make demo        two CAN nodes end to end, with numbers in simulated bus time
#   make examples    build the demo programs
#   make all-checks  everything above except the long fuzz

CC ?= gcc
CLANG ?= clang
BUILD := build

WARN := -std=c11 -Wall -Wextra -Werror -Wpedantic -Wshadow -Wconversion -Wsign-conversion \
        -Wstrict-prototypes -Wmissing-prototypes -Wcast-qual -Wundef -Wformat=2 -Wvla \
        -Wnull-dereference -Wdouble-promotion -Wswitch-enum
INC := -Iinclude -Idrivers -Imodels -Iboot
SAN := -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer

LIB_SRC := $(sort $(wildcard src/*.c) $(wildcard drivers/*.c) $(wildcard models/*.c) $(wildcard boot/*.c))
TEST_SRC := $(sort $(wildcard tests/*.c))
LIB_OBJ := $(patsubst %.c,$(BUILD)/lib/%.o,$(LIB_SRC))
SAN_OBJ := $(patsubst %.c,$(BUILD)/san/%.o,$(LIB_SRC) $(TEST_SRC))
ALL_C := $(LIB_SRC) $(TEST_SRC) $(wildcard examples/*.c) $(wildcard tools/*.c) $(wildcard fuzz/*.c)
FW_FILES := $(wildcard firmware/*.c firmware/*.h firmware/boot/*.c firmware/boot/*.h firmware/stm32f4/*.c firmware/stm32f4/*.h)
ALL_H := $(wildcard include/canlite/*.h) $(wildcard drivers/*.h) $(wildcard models/*.h) $(wildcard boot/*.h) $(wildcard fuzz/*.h) tests/minitest.h

.PHONY: all test test-plain lint nomalloc fuzz fuzz-replay fuzz-merge examples all-checks clean \
        format coverage vcan-demo mutation

all: $(BUILD)/libcanlite.a

$(BUILD)/lib/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(WARN) $(INC) -O2 -g -c $< -o $@

$(BUILD)/san/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(WARN) $(INC) -O1 -g $(SAN) -c $< -o $@

$(BUILD)/libcanlite.a: $(LIB_OBJ)
	ar rcs $@ $^

$(BUILD)/san/run_tests: $(SAN_OBJ)
	$(CC) $(SAN) $^ -o $@

test: $(BUILD)/san/run_tests
	$(BUILD)/san/run_tests

# Line coverage of the library by the unit tests (gcc and gcov): one line per file.
COV_OBJ := $(patsubst %.c,$(BUILD)/cov/%.o,$(LIB_SRC) $(TEST_SRC))

$(BUILD)/cov/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(WARN) $(INC) -O0 -g --coverage -c $< -o $@

$(BUILD)/cov/run_tests: $(COV_OBJ)
	$(CC) --coverage $^ -o $@

coverage: $(BUILD)/cov/run_tests
	@$(BUILD)/cov/run_tests > /dev/null
	@tools/coverage-summary.sh $(BUILD)/cov $(LIB_SRC)

vcan-demo: $(BUILD)/vcan_demo
	tools/vcan_demo.sh

mutation:
	tools/mutation-check.sh

test-plain: $(BUILD)/libcanlite.a $(patsubst %.c,$(BUILD)/lib/%.o,$(TEST_SRC))
	$(CC) $(patsubst %.c,$(BUILD)/lib/%.o,$(TEST_SRC)) $(BUILD)/libcanlite.a -o $(BUILD)/run_tests_plain
	$(BUILD)/run_tests_plain

# --- static checks -------------------------------------------------------

lint: lint-cppcheck lint-tidy lint-format

lint-cppcheck:
	cppcheck --error-exitcode=1 --enable=warning,style,performance,portability \
	  --inline-suppr --std=c11 --suppress=missingIncludeSystem --suppress=unusedFunction \
	  --quiet $(INC) -Ifuzz -Itests $(ALL_C)

lint-tidy:
	clang-tidy --quiet $(ALL_C) -- $(WARN) $(INC) -Ifuzz -Itests -D_POSIX_C_SOURCE=200809L

lint-format:
	clang-format --dry-run -Werror $(ALL_C) $(ALL_H) $(FW_FILES)

format:
	clang-format -i $(ALL_C) $(ALL_H) $(FW_FILES)

# The library must not call the heap. Look at the undefined symbols of the
# library objects (models and drivers included).
nomalloc: $(BUILD)/libcanlite.a
	@bad=$$(nm -u $(LIB_OBJ) | grep -E ' (malloc|calloc|realloc|free|aligned_alloc|posix_memalign|strdup)$$' || true); \
	if [ -n "$$bad" ]; then echo "heap use found:"; echo "$$bad"; exit 1; fi; \
	echo "nomalloc: ok ($(words $(LIB_OBJ)) objects, no heap symbols)"

# --- fuzzing -------------------------------------------------------------

FUZZ_SRC := fuzz/fuzz_decode.c src/can.c src/status.c

# Replays every file in fuzz/corpus through the decoder, then 200000 seeded random
# inputs (always the same ones), all with sanitizers. No libFuzzer needed.
$(BUILD)/fuzz_replay: fuzz/replay_main.c $(FUZZ_SRC)
	@mkdir -p $(BUILD)
	$(CC) $(WARN) $(INC) -Ifuzz -D_POSIX_C_SOURCE=200809L -O1 -g $(SAN) $^ -o $@

fuzz-replay: $(BUILD)/fuzz_replay
	$(BUILD)/fuzz_replay fuzz/corpus
	$(BUILD)/fuzz_replay --seeded 200000 1

# Real coverage-guided fuzzing with libFuzzer (needs clang). 60 seconds by default;
# FUZZ_SECONDS=600 make fuzz  for longer. Any crash file lands in the current folder.
FUZZ_SECONDS ?= 60
$(BUILD)/fuzz_libfuzzer: $(FUZZ_SRC)
	@mkdir -p $(BUILD)
	$(CLANG) -std=c11 $(INC) -Ifuzz -O1 -g -fsanitize=fuzzer,address,undefined $^ -o $@

fuzz: $(BUILD)/fuzz_libfuzzer
	@mkdir -p $(BUILD)/fuzz_work
	cp -n fuzz/corpus/* $(BUILD)/fuzz_work/ 2>/dev/null || true
	$(BUILD)/fuzz_libfuzzer -max_total_time=$(FUZZ_SECONDS) -max_len=900 $(BUILD)/fuzz_work

# Shrink the working corpus to the files that add coverage, and keep them in the repo.
fuzz-merge: $(BUILD)/fuzz_libfuzzer
	$(BUILD)/fuzz_libfuzzer -merge=1 -max_len=900 fuzz/corpus $(BUILD)/fuzz_work

# --- examples and tools --------------------------------------------------

EXAMPLES := $(patsubst examples/%.c,$(BUILD)/%,$(wildcard examples/*.c))

$(BUILD)/%: examples/%.c $(BUILD)/libcanlite.a
	$(CC) $(WARN) $(INC) -O2 -g $< $(BUILD)/libcanlite.a -o $@

examples: $(EXAMPLES)

$(BUILD)/vcan_demo: tools/vcan_demo.c $(BUILD)/libcanlite.a
	$(CC) $(WARN) $(INC) -D_POSIX_C_SOURCE=200809L -O2 -g $< $(BUILD)/libcanlite.a -o $@

# --- CAN response time analysis against the simulated bus (Python 3, no packages) ---

RTA_SETS ?= 2000
RTA_JOBS ?= 4
RTA_OUT ?= $(BUILD)/can-rta.json

$(BUILD)/can_sched_sim: tools/can_sched_sim.c $(BUILD)/libcanlite.a
	$(CC) $(WARN) $(INC) -O2 -g $< $(BUILD)/libcanlite.a -o $@

.PHONY: rta rta-test rta-figure
rta-test: $(BUILD)/can_sched_sim
	python3 -m unittest discover -s tests -p 'test_can_rta*.py' -v

rta: $(BUILD)/can_sched_sim
	python3 tools/can_rta_check.py --sets $(RTA_SETS) --jobs $(RTA_JOBS) --out $(RTA_OUT)

rta-figure:
	python3 tools/can_rta_figure.py docs/can-rta.json docs/can-rta.svg

# --- bus-off recovery against a second model in Python -------------------

$(BUILD)/can_busoff_sim: tools/can_busoff_sim.c $(BUILD)/libcanlite.a
	$(CC) $(WARN) $(INC) -O2 -g $< $(BUILD)/libcanlite.a -o $@

.PHONY: busoff-check
busoff-check: $(BUILD)/can_busoff_sim
	python3 tools/can_busoff_check.py

# --- firmware update: cut the power everywhere (Python 3, no packages) ---

BOOT_JOBS ?= 4
BOOT_OUT ?= $(BUILD)/boot-check.json

$(BUILD)/boot_sim: tools/boot_sim.c $(BUILD)/libcanlite.a
	$(CC) $(WARN) $(INC) -O2 -g $< $(BUILD)/libcanlite.a -o $@

.PHONY: boot-check boot-figure
boot-check: $(BUILD)/boot_sim
	python3 tools/boot_check.py --jobs $(BOOT_JOBS) --out $(BOOT_OUT)

boot-figure:
	python3 tools/boot_figure.py docs/boot-check.json docs/boot-check.svg

# --- bxCAN driver for STM32F4 (docs/BXCAN.md) ---

BXCAN_WARN ?= $(WARN)
BXCAN_SRC := drivers/bxcan.c drivers/bxcan_isotp.c models/bxcan_model.c src/isotp.c src/can.c src/status.c

.PHONY: bxcan-test bxcan-mutants bxcan-ring bxcan-regs-check bxcan-fw bxcan-renode nucleo-fw nucleo-flash-ecu nucleo-flash-tester
# Only the driver's own tests, for the planted bugs.
$(BUILD)/bxcan_tests: $(BXCAN_SRC) tests/test_bxcan.c tools/bxcan_test_main.c $(wildcard drivers/bxcan*.h models/bxcan*.h)
	@mkdir -p $(BUILD)
	$(CC) $(BXCAN_WARN) $(INC) -Itests -O1 -g $(SAN) $(filter %.c,$^) -o $@
bxcan-test: $(BUILD)/bxcan_tests
	$(BUILD)/bxcan_tests
bxcan-mutants:
	python3 tools/bxcan_mutants.py
# Two nodes end to end: transfers, bus-off and recovery, numbers in simulated bus time (computed,
# not measured). With arm-none-eabi-gcc it also prints flash and RAM of the STM32F446 build.
.PHONY: demo
$(BUILD)/can_demo: $(BXCAN_SRC) tools/can_demo.c $(wildcard drivers/bxcan*.h models/bxcan*.h include/canlite/*.h)
	@mkdir -p $(BUILD)
	@$(CC) $(WARN) $(INC) -O2 $(filter %.c,$^) -o $@
demo: $(BUILD)/can_demo
	@$(BUILD)/can_demo
	@printf '\n4. Flash and RAM, STM32F446 build (nothing runs on a chip)\n\n'
	@if echo | arm-none-eabi-gcc --specs=nano.specs -E - >/dev/null 2>&1; then \
	  $(MAKE) -s -f firmware/stm32f4/Makefile OUT=build/demo-size EXTRA=-DBOARD_HSE_BYPASS demo-size; \
	else echo "   skipped: needs arm-none-eabi-gcc with newlib"; fi
# ISO-TP between two nodes while random things go wrong. The same seed gives the same run.
.PHONY: isotp-adversary isotp-adversary-mutants
ADVERSARY_FIRST ?= 1
ADVERSARY_SEEDS ?= 100000
$(BUILD)/isotp_adversary: $(BXCAN_SRC) tools/isotp_adversary.c $(wildcard drivers/bxcan*.h models/bxcan*.h include/canlite/*.h)
	@mkdir -p $(BUILD)
	$(CC) $(BXCAN_WARN) $(INC) -O2 -g $(SAN) $(filter %.c,$^) -o $@
isotp-adversary: $(BUILD)/isotp_adversary
	$(BUILD)/isotp_adversary $(ADVERSARY_FIRST) $(ADVERSARY_SEEDS) $(ADVERSARY_STOP)
# The same with planted bugs. Each one must break a rule.
isotp-adversary-mutants:
	python3 tools/bxcan_mutants.py --adversary
# The receive ring with a real second thread, under ThreadSanitizer.
bxcan-ring:
	@mkdir -p $(BUILD)
	$(CC) $(WARN) $(INC) -O2 -g -fsanitize=thread -pthread tools/bxcan_ring_threads.c -o $(BUILD)/bxcan_ring_threads
	$(BUILD)/bxcan_ring_threads
	@# The same with the ordering taken out must be reported, or this check sees nothing.
	@# ThreadSanitizer can miss a race in one run (it did once in CI), so it gets 10 tries.
	@mkdir -p $(BUILD)/ring_bug
	@sed 's/memory_order_release/memory_order_relaxed/; s/memory_order_acquire/memory_order_relaxed/' \
	  drivers/bxcan_ring.h > $(BUILD)/ring_bug/bxcan_ring.h
	@$(CC) $(WARN) -I$(BUILD)/ring_bug $(INC) -O2 -g -fsanitize=thread -pthread tools/bxcan_ring_threads.c \
	  -o $(BUILD)/bxcan_ring_bug
	@for try in 1 2 3 4 5 6 7 8 9 10; do $(BUILD)/bxcan_ring_bug > $(BUILD)/ring_bug/log 2>&1 || break; done; \
	  if grep -q "data race" $(BUILD)/ring_bug/log; then echo "bxcan-ring: planted ordering bug caught (try $$try)"; \
	  else echo "planted ordering bug NOT caught"; exit 1; fi
bxcan-regs-check:
	tools/bxcan-regs-check.sh
bxcan-fw:
	$(MAKE) -f firmware/stm32f4/Makefile
# Nucleo boards (docs/BRINGUP.md). Their own folder, so the crystal build is not reused.
NUCLEO = $(MAKE) -f firmware/stm32f4/Makefile OUT=build/nucleo EXTRA=-DBOARD_HSE_BYPASS
nucleo-fw:
	$(NUCLEO)
nucleo-flash-ecu nucleo-flash-tester: nucleo-flash-%: nucleo-fw
	st-flash $(if $(SERIAL),--serial $(SERIAL)) --connect-under-reset --reset write build/nucleo/$*.bin 0x08000000
# Needs Renode: tools/fetch-renode.sh (CI does this).
bxcan-renode:
	python3 tools/bxcan_renode_check.py --renode third_party/renode/renode --mutants
# Flash, RAM and stack of the driver and ISO-TP, built as for a Nucleo-F446RE. Nothing is run.
.PHONY: bxcan-size
bxcan-size:
	$(MAKE) -f firmware/stm32f4/Makefile OUT=build/size EXTRA=-DBOARD_HSE_BYPASS sizes

all-checks: test nomalloc fuzz-replay lint

# --- FreeRTOS firmware on an emulated Cortex-M3 (see firmware/README.md) ---

.PHONY: rtos rtos-run rtos-test rtos-gdb-server rtos-gdb boot boot-test
rtos:
	$(MAKE) -f firmware/Makefile rtos
rtos-run rtos-test rtos-gdb-server rtos-gdb: rtos-%:
	$(MAKE) -f firmware/Makefile $*
# The bootloader and updatable images. BOOT_TEST_ARGS="--stride 8" for a quick run.
boot boot-test:
	$(MAKE) -f firmware/Makefile $@

clean:
	rm -rf $(BUILD)
