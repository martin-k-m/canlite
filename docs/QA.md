# QA log

What was run, where, and what came out. Every number here was read off a real run. Rows marked "CI" and the dated sections for 23 and 24 Dec come from the runs they name. The other rows of the table are from 21 and 22 Dec 2026, from a fresh `git clone` of this repository on a Windows laptop under WSL2 (Ubuntu, Linux kernel 6.18.58 WSL2). Tools: gcc 15.2.0, clang 21.1.8, clang-tidy 21.1, cppcheck 2.19.0, GNU make. Nothing was run on a microcontroller or on real CAN, I2C or SPI hardware.

| What | Command | Result |
|---|---|---|
| Unit tests (ASan + UBSan, `-fno-sanitize-recover`) | `make test` | 189 tests, 625,746 checks, 0 failures (25 Dec) |
| Warnings as errors | part of every build | `-Wall -Wextra -Werror -Wpedantic -Wshadow -Wconversion -Wsign-conversion -Wstrict-prototypes -Wmissing-prototypes -Wcast-qual -Wundef -Wformat=2 -Wvla -Wnull-dereference -Wdouble-promotion -Wswitch-enum`, clean |
| Static analysis and format | `make lint` | exit 0: cppcheck (warning, style, performance, portability), clang-tidy (bugprone, cert, clang-analyzer, misc, performance, portability, readability subset, warnings as errors), clang-format |
| No heap in the library | `make nomalloc` | 17 objects (CI, 23 Dec), no `malloc`, `calloc`, `realloc`, `free`, `aligned_alloc`, `posix_memalign` or `strdup` symbols |
| Line coverage by the unit tests | `make coverage` | 96.0% of 3,461 library lines (gcc 15.2 and gcov, 24 Dec) |
| Fuzz corpus replay | `make fuzz-replay` | 122 recorded files and 200,000 seeded inputs, sanitizers on, no property broken |
| libFuzzer | `make fuzz FUZZ_SECONDS=45` | 1,621,601 inputs in 46 seconds, no crash, no property broken |
| Mutation check | `make mutation` | 38 mutants, 38 caught by the unit tests (8 were added on 23 Dec for bus-off recovery and the REC rule) |
| Kernel interop | `tools/vcan_demo.sh` | raw frames: 6 of 6 arrive unchanged; ISO-TP against the Linux kernel's ISO-TP: 22 of 22 runs pass, ALL PASSED |
| CI (GitHub Actions, ubuntu-latest) | push to main | test, nomalloc, fuzz-replay and lint pass; the vcan step prints SKIP there (no vcan module on that runner) |

## Things found by the checks

- **AddressSanitizer, flash driver.** A page program is 4 + 256 bytes, and the driver passed its 68-byte receive buffer for the answer. Found while writing the driver tests. Fixed: transfers that do not need an answer now pass no receive buffer.
- **I2C bus-busy detection.** The first version of the master treated "SDA and SCL both high" as "bus free". Both are high between the bits of a byte too, so a second master started in the middle of a transaction. `test_two_masters_one_waits` failed. Fixed: a master now tracks START and STOP.
- **SPI sampling.** The first version let the master read MISO after the slave had already reacted to the same edge, so a mode mismatch did not produce garbage in all cases. Fixed: samplers now see the level from just before the edge.
- **Mutation check gap.** A sender that ignored the receiver's block size was caught by no test. `test_sender_stops_after_a_block_and_waits` was added and the gap closed.
- **Lint on new files.** The first fresh-clone run found four cppcheck style findings in the newest files. Fixed before the final push.

## Added on 22 Dec 2026

- Sensor model rebuilt from the TMP102 datasheet: read-only configuration bits, extended 13-bit mode, comparator and interrupt alert with the fault queue. 7 tests.
- Flash model checked against the W25Q64JV-DTR datasheet: fast read, 32 KiB and 64 KiB block erase, both chip-erase opcodes, power-down, status register bits. 4 tests.
- `i2c_master_bus_clear` (nine clocks and a STOP) with 3 tests.
- Found while doing this: the release build (`-O2`) of the new sensor code failed with `-Wnull-dereference` where the sanitizer build passed; fixed with an explicit check. The first version of the extended-mode test expected the wrong value for AL because POL was set by the same write; the model was right and the test was wrong.

## How the mutation check works

`tools/mutation-check.sh` copies the repo to a scratch folder, makes one deliberate bug (for example "skip the CRC comparison", "use 0x1685A as the CRC-17 polynomial", "the I2C master ignores that it lost arbitration", "swap the SPI slave's leading and trailing edges"), and runs the checks. The 38 bugs are listed in the script. They are bugs chosen by hand, so "38 of 38" means the tests are sensitive to those mistakes and says nothing about mistakes nobody thought of.

The fuzz replay catches only bugs where the decoder and encoder disagree. A bug that is the same on both sides, like a wrong table entry or a wrong polynomial, is invisible to it and is caught by the unit tests (the published CRC check values and the DLC table test).

## Not checked

- Anything on real hardware, any real bus timing, any real device.
- Bit-exactness against ISO 11898-1 (see [LIMITS.md](LIMITS.md)).
- The sensor and flash models against real parts. They were compared with datasheets on 22 Dec (see LIMITS.md for which, and what was not read).
- Other compilers or targets: only gcc on x86-64 Linux was used to build and run, with clang used for clang-tidy and libFuzzer.
- Windows and macOS builds. The library itself is portable C, but `tools/vcan_demo` is Linux only and nothing here was built on those systems.

## 22 December 2026: FreeRTOS firmware

Ubuntu (WSL2), arm-none-eabi-gcc 14.2.1, QEMU 10.2.1, FreeRTOS V11.3.3.

- `make rtos-test`: 13 tests in QEMU, 0 failures.
- `make test`: 94 tests, 42,568 checks, 0 failures (one new test for the one-byte sensor config).
- `make nomalloc`, `make fuzz-replay`, `make lint`: clean. `lint` covers the firmware for formatting only.

## 22 December 2026: CAN response times

Ubuntu (WSL2), gcc 15.2, Python 3.14.

- `make rta RTA_SETS=5000 RTA_OUT=docs/can-rta.json`: 5,000 sets, 42,213 messages, 3,268,983 frames, no response above its bound, no frame longer than the formula. CI repeats this run and fails if `docs/can-rta.json` or the figure changes.
- In the worst-case runs, 148 of 42,213 messages stayed more than one bit time below the bound with real frame lengths. The bound counts a more urgent message queued up to one bit time after the frame starts, and the simulator has no such overlap. With that margin cut to 1 ns, 30 messages are left. In the first 1,500 sets there were 7 of these. In all 7 a message arrived at the very nanosecond another frame started, where the bound counts it and the simulated run (which releases 1 ns later) does not.
- `make test`: 97 tests, 42,643 checks, 0 failures. Three new tests for the priority send queue and idle time.

## 23 December 2026: firmware update

Laptop: Ubuntu (WSL2), arm-none-eabi-gcc 14.2.1, QEMU 10.2.1. CI: GitHub Actions, ubuntu-latest.

- `make boot-check BOOT_OUT=docs/boot-check.json` (run in CI, which repeats it and fails if a number changes): 21,700 single cuts and 28,152 pairs of cuts, 0 bricked. 3,734 damaged transfers, no wrong image accepted. 8 of 8 planted bugs found.
- `make boot-test BOOT_TEST_ARGS="--jobs 6 --random-kills 200 --out docs/boot-qemu.json"` (laptop, 645 seconds): 4 tests, 194 cuts in flash steps, 200 kills at random moments, 0 failures. CI runs every 8th step and 20 random kills.
- `make test`: 107 tests, 42,726 checks, 0 failures. 10 new tests for the bootloader and its flash model.
- Found while doing this, in the test and not in the bootloader: with the bug "record CRC not checked" the simulator itself crashed on a record that named slot 255, and the crash was counted as "bug found". The simulator now handles that record and a crash fails the run. The same look showed that two "bricks" of another bug were an old image that ran, so that has its own count now.

## 23 December 2026: bus-off recovery

Laptop: Ubuntu (WSL2), fresh clone of the branch. CI: GitHub Actions, ubuntu-latest.

- `make test`: 114 tests, 43,060 checks, 0 failures. 7 new tests for bus-off recovery and rule 8.
- `make busoff-check`: 2,000 random cases, 122,341 good frames, 0 mismatches between the C bus and the Python model. Five bugs were also planted in the C code by hand, one at a time, to see that this check notices them (not scripted, so `make` does not repeat it): 127 groups, 10-bit groups, a split idle run lost, a short run kept, frame slots not counted. It reported mismatches for all five.
- `tools/mutation-check.sh`: 38 of 38 caught. The first run caught 37: the rule 8 test stopped at REC 128, where counting down by one also gives 127. The test now reaches 160.
- Rules read in Bosch CAN Specification 2.0 (1991), Part A, fault confinement, rules 8 and 12.

## 23 December 2026: CAN response times with bus errors

Laptop: Ubuntu (WSL2), gcc 15.2, Python 3.13.

- `RTA_ERROR_SETS=2000 make rta-test`: 17 tests, 0 failures. 2,000 sets, 16,885 messages, 60,736 runs, no response above its bound with errors, all 16,885 messages seen above the error-free bound. Highest response seen: 100.0% of its bound (rounded).
- With `+ lost` deleted from the busy period equation, one test fails (the second instance worked by hand). That deletion changes the busy period and the per-instance values, not the worst response in that case.

## 23 December 2026: driver faults, edges and receive budget

CI only (GitHub Actions, ubuntu-latest).

- `make test`: 158 tests, 134,096 checks, 0 failures. `make nomalloc`, `make lint`: clean.
- `make bxcan-test bxcan-mutants`: 44 tests, 91,036 checks, 0 failures; 50 of 50 planted bugs caught.
- Found by the new tests, in the driver's ISO-TP layer: with block size 0, a sender that went bus-off kept handing out frames that the driver refused, and ended with `CL_OK`. A send waiting for flow control ran into its timeout instead of reporting bus-off. The failing tests were committed first (CI red), then the fix.
- Found in the new analysis itself: the first version assumed a 44-bit data frame. The test against the frame encoder gave 45. Only a remote frame gets down to 44.
- Bit timing: 8,064 clock, bit rate and sample point cases against a second search that tries every prescaler. No difference found.
- Not run for this change: `make coverage`, `make mutation`, `make fuzz`, the vcan demo (no vcan on the runner).

## 23 December 2026: when a send is done

CI only (GitHub Actions, ubuntu-latest).

- `make test`: 171 tests, 626,484 checks, 0 failures. `make nomalloc`, `make lint`: clean.
- `make bxcan-test bxcan-mutants`: 56 tests, 583,404 checks, 0 failures; 63 of 63 planted bugs caught.
- Two known holes closed in the driver's ISO-TP layer: a send whose last frame was queued said `CL_OK` even if bus-off then dropped it, and a bus-off between two polls was not seen. 10 new driver tests were committed first. 8 of them failed (CI red). The other 2 are guards that passed before and must still pass.
- Found next to them and fixed: a flush or a driver restart in the middle of a message could end as `CL_OK`; a frame of an old message could go out in front of a new one; a send with no partner on the bus could run for ever.
- Found by a second read of the first fix, with 2 more tests that failed first: a flow control with no room in the driver stopped every timeout, and a flush of an empty queue ended a send. `bxcan_init` also read a field before it was set. All three are fixed.
- Found by two planted bugs that no test caught: two checks in the first version of the fix did nothing. They were removed.
- Random faults: 4,239 sends ended with `CL_OK`, none of them wrongly, 1,240 ended with an error, 29 bus-offs were not seen by the ISO-TP layer.
- `make bxcan-ring` failed once in CI on unchanged ring code: ThreadSanitizer did not report the planted ordering bug in that run. The planted bug now gets 10 tries. The real ring still runs once, so a clean run is evidence and not proof.
- `make bxcan-size`: 6,460 bytes of flash for the driver and ISO-TP. The table is in BXCAN.md.
- Not run for this change: `make coverage`, `make mutation`, `make fuzz`, the vcan demo (no vcan on the runner).

## 23 December 2026: check against the STM32F446 manual

A reading of documents, done with Claude Code. Nothing ran on a board. The result is in [BXCAN.md](BXCAN.md), "Check against the STM32F446 documents".

- One driver bug found: after `bxcan_init` during bus-off, the driver did not wait for the running recovery. The test went in first and failed in CI (6 checks), then the fix.
- `make test`: 172 tests, 626,495 checks, 0 failures. `make bxcan-test bxcan-mutants`: 57 tests, 583,415 checks, 0 failures; 64 of 64 planted bugs caught. CI only.
- `make bxcan-size`: 6,468 bytes of flash for the driver and ISO-TP, 8 more than before.

## 24 December 2026: attacking the ISO-TP layer

CI only (GitHub Actions, dates in UTC). Two nodes on the fake controller. Nothing was run on a board or a real bus.

`make isotp-adversary` gives two nodes random settings and lets both send at once, while frames fail, acknowledges get lost, nodes go bus-off, flush, restart, stall and overflow, cables are pulled and the clock wraps. It reads the frames on the wire by itself. The rules it checks are at the top of `tools/isotp_adversary.c`.

- Last run: 100,000 seeds, no rule broken, no sanitizer finding. 9,133,114 sends: 3,361,074 ended with `CL_OK`, 5,772,040 with an error. 11,943,120 frame errors, 488,699 bus-offs, 400,488 driver restarts, 33,016 clock wraps.
- An earlier version with fewer kinds of faults ran 200,000 seeds, also with no rule broken.
- **`CL_OK` held:** no send ended with `CL_OK` before each of its frames was acknowledged, once and in order. That was also so before the fixes below.
- **`CL_OK` does not mean delivered:** in 430,300 of those sends the other program did not get the message. Each time one of seven known reasons had happened, most often a full ring or FIFO (238,168) or a last message that was not taken yet (111,853). The faults are far more frequent here than on a real bus, so this is no rate to expect.
- `make test`: 179 tests, 624,931 checks, 0 failures. `make bxcan-test bxcan-mutants`: 61 tests, 581,807 checks, 0 failures; 71 of 71 planted bugs caught.
- `make isotp-adversary-mutants`: 33 of 33 planted bugs caught. Three more planted bugs were not found in 20,000 random runs. They are about where a gap is marked, and only the written tests in `tests/test_bxcan.c` find them. So "no rule broken" does not mean "no bug".

**Three bugs found on the receiving side, all fixed.** Before the fixes, 2,938 of 20,000 runs broke a rule (one of them a false alarm), and 87 of them handed the program a wrong message.

1. A message too long for the buffer did not end the reception before it. Its data could be glued to the old message.
2. "Go on" was sent for a reception that had already ended. The sender then sent the whole message to nobody.
3. Frames lost by the driver were not reported to ISO-TP. With a 4-bit sequence number, the end of one message could be glued to the next.

Written tests for each went in before the fix and failed in CI. The first fix for number 3 was wrong: it noticed that a frame was lost but not where, and 58 of 20,000 runs still gave wrong data. Now the driver marks the frame behind the gap.

The harness had mistakes too: several rules were wrong or too strict at first and had to be corrected, for example for a single frame that CAN repeats, or a flush that also throws away the flow control for the other node.

Not covered: real timing and a real bus, more than two ISO-TP nodes, 29-bit identifiers, CAN-FD, the WAIT flow control, a node that misses frames which another node acknowledges without noticing it itself. `make coverage`, `make mutation`, `make fuzz` and the vcan demo were not run for this change.

## 24 December 2026: the two changes above in one branch

The manual check and the ISO-TP attack were written side by side. This is both together. CI only.

- `make test`: 180 tests, 624,942 checks, 0 failures. `make bxcan-test bxcan-mutants`: 62 tests, 581,818 checks, 0 failures; 72 of 72 planted bugs caught.
- `make isotp-adversary`: 100,000 seeds, no rule broken. 9,094,646 sends: 3,370,970 ended with `CL_OK`, 5,723,676 with an error. In 431,368 of the `CL_OK` sends the other program did not get the message, each time for one of the seven known reasons. `make isotp-adversary-mutants`: 33 of 33 caught.
- Random faults in the host tests: 4,304 sends ended with `CL_OK`, none of them wrongly, 1,165 ended with an error, 38 bus-offs were not seen by the ISO-TP layer.
- `make bxcan-size`: 6,816 bytes of flash and 456 bytes of structs in RAM for the driver and ISO-TP.
- The sections above give the numbers of each change alone.

## 24 December 2026: a pause that could be skipped

Found by a code review of this branch, not by the random test. CI only. Nothing was run on a board.

- **The bug:** the receiver asks for a pause between frames (STmin). While a flow control was waiting, the driver layer did not look at the pause, because a flow control goes first. If its reception then ended, the flow control was thrown away and the next data frame went out in its place, with no pause.
- **Why 100,000 random runs missed it:** no rule looked at the pause. Now one does (`pause_too_short`). With this rule and without the fix, 1,153 of 100,000 runs broke it.
- The written test and the rule went in first and failed in CI (6dbf75a), then the fix (5c77adf). The flow control is now thrown away before the pause is checked.
- `make isotp-adversary` with the fix: 100,000 seeds, no rule broken, 10,677,005 pauses measured. 9,131,877 sends: 3,360,980 ended with `CL_OK`, 5,770,897 with an error. In 430,320 of the `CL_OK` sends the other program did not get the message, each time for one of the seven known reasons.
- `make isotp-adversary-mutants`: 36 of 36 planted bugs caught, three of them about the pause.
- `make test`: 180 tests, 625,005 checks, 0 failures. `make bxcan-test bxcan-mutants`: 62 tests, 581,881 checks, 0 failures; 72 of 72 planted bugs caught.
- `make bxcan-size`: 6,860 bytes of flash for the driver and ISO-TP, 52 more than before.
- The numbers above are for the ISO-TP branch alone. Together with the manual check: `make test` 181 tests, 625,016 checks, 0 failures. `make bxcan-test bxcan-mutants` 63 tests, 581,892 checks, 0 failures; 73 of 73 caught. `make isotp-adversary` 100,000 seeds, no rule broken, 10,683,120 pauses measured, 9,094,839 sends, 3,371,303 of them `CL_OK`. `make bxcan-size` 6,868 bytes.

## 24 December 2026: four bugs from a code review

Found by reading, then each one shown by a test that failed in CI before its fix. Nothing was run on a board.

| Bug | Failing test | Fix |
|---|---|---|
| A record sector that can no longer be written stopped every start, although both images were good. `boot_select` now starts the old image | 31e7b64 | b452586 |
| The answer to "finish" got lost, the tester asked again and was refused, although the switch was made. Now the answer is yes again | 1465dd4 | 749da96 |
| Without the bxCAN layer, the ISO-TP pause (STmin) could be almost 1 ms too short. It now takes one more tick | 6e493fd | 5fc639a |
| A first frame that announces 7 bytes was accepted. That message fits in a single frame, so it is now ignored | cc95ee0 | c418062 |

- **Why the power cuts missed the first one:** the flash model has no sector that stays broken. 49,852 power cuts say nothing about that.
- **Part of the first fix:** `boot_confirm` now takes the slot that runs. Without this, the old image could confirm the new one that never proved itself. The host test covers it. The broken sector was not tried in QEMU.
- `make test`: 184 tests, 625,102 checks, 0 failures.
- `make bxcan-size`: 6,884 bytes of flash for the driver and ISO-TP, 16 more than before.
- `make boot-check`: the same numbers as before, also for the eight planted bugs.
- The log in `docs/samples/can-bus-demo.log` showed the pause bug: two frames started 0.33 ms apart where the receiver had asked for a pause of 1 ms. It is made again with the fix. The copy in `tracelite/tests/data` is test input and stays as it was.
- Laptop (Ubuntu in WSL2): `tools/vcan_demo.sh`, all 22 runs against the Linux kernel's ISO-TP pass. `tools/mutation-check.sh isotp-stmin-ignored`: caught. The other 37 were not run again.

## 25 December 2026: two bugs seen in other projects

Laptop (Ubuntu in WSL2). Nothing was run on a board. Both tests passed on the code as it was, so no code changed. Each was then run against a planted copy of the other project's bug and failed.

- Block size 0 means one flow control for the whole message ([isotp-c issue 39](https://github.com/lishen2/isotp-c/issues/39)): `test_block_size_zero_means_one_flow_control`, 4,095 bytes.
- Length code 15 on a classic frame must not write past the receive buffer ([Zephyr issue 122931](https://github.com/zephyrproject-rtos/zephyr/issues/122931)): `test_isotp_length_code_15`.
- `make test`: 187 tests, 625,730 checks, 0 failures. `make bxcan-test`: 64 tests, 581,915 checks, 0 failures.

## 25 December 2026: update over a first image on trial

Laptop (Ubuntu in WSL2). Nothing was run on a board.

- Found by review: on a blank device, after an update and before the reset, a second start request was accepted and erased the only image. `test_boot_no_update_over_a_first_image_on_trial` failed (6 checks), then the fix.
- `make test`: 189 tests, 625,746 checks, 0 failures. `make bxcan-test`: 64 tests, 581,915 checks, 0 failures.
- `make boot-check`: the committed numbers did not change.
- Found by review and not fixed: three power cuts during a trial use up the three tries ([LIMITS.md](LIMITS.md#firmware-update)).
