# QA log

What was run, where, and what came out. Every number here was read off a real run on 21 Dec 2026, from a fresh `git clone` of this repository on a Windows laptop under WSL2 (Ubuntu, Linux kernel 6.18.58 WSL2). Tools: gcc 15.2.0, clang 21.1.8, clang-tidy 21.1, cppcheck 2.19.0, GNU make. Nothing was run on a microcontroller or on real CAN, I2C or SPI hardware.

| What | Command | Result |
|---|---|---|
| Unit tests (ASan + UBSan, `-fno-sanitize-recover`) | `make test` | 79 tests, 42,293 checks, 0 failures |
| Warnings as errors | part of every build | `-Wall -Wextra -Werror -Wpedantic -Wshadow -Wconversion -Wsign-conversion -Wstrict-prototypes -Wmissing-prototypes -Wcast-qual -Wundef -Wformat=2 -Wvla -Wnull-dereference -Wdouble-promotion -Wswitch-enum`, clean |
| Static analysis and format | `make lint` | exit 0: cppcheck (warning, style, performance, portability), clang-tidy (bugprone, cert, clang-analyzer, misc, performance, portability, readability subset, warnings as errors), clang-format |
| No heap in the library | `make nomalloc` | 11 objects, no `malloc`, `calloc`, `realloc`, `free`, `aligned_alloc`, `posix_memalign` or `strdup` symbols |
| Line coverage by the unit tests | `make coverage` | 94.7% of 1,992 library lines (gcc and gcov; per-file numbers from 85% to 100%) |
| Fuzz corpus replay | `make fuzz-replay` | 122 recorded files and 200,000 seeded inputs, sanitizers on, no property broken |
| libFuzzer | `make fuzz FUZZ_SECONDS=45` | 1,621,601 inputs in 46 seconds, no crash, no property broken |
| Mutation check | `make mutation` | 18 mutants, 18 caught by the unit tests (fuzz replay also caught 5, the vcan interop run also caught 1) |
| Kernel interop | `tools/vcan_demo.sh` | raw frames: 6 of 6 arrive unchanged; ISO-TP against the Linux kernel's ISO-TP: 22 of 22 runs pass, ALL PASSED |
| CI (GitHub Actions, ubuntu-latest) | push to main | test, nomalloc, fuzz-replay and lint pass; the vcan step prints SKIP there (no vcan module on that runner) |

## Things found by the checks

- **AddressSanitizer, flash driver.** A page program is 4 + 256 bytes, and the driver passed its 68-byte receive buffer for the answer. Found while writing the driver tests. Fixed: transfers that do not need an answer now pass no receive buffer.
- **I2C bus-busy detection.** The first version of the master treated "SDA and SCL both high" as "bus free". Both are high between the bits of a byte too, so a second master started in the middle of a transaction. `test_two_masters_one_waits` failed. Fixed: a master now tracks START and STOP.
- **SPI sampling.** The first version let the master read MISO after the slave had already reacted to the same edge, so a mode mismatch did not produce garbage in all cases. Fixed: samplers now see the level from just before the edge.
- **Mutation check gap.** A sender that ignored the receiver's block size was caught by no test. `test_sender_stops_after_a_block_and_waits` was added and the gap closed.
- **Lint on new files.** The first fresh-clone run found four cppcheck style findings in the newest files. Fixed before the final push.

## How the mutation check works

`tools/mutation-check.sh` copies the repo to a scratch folder, makes one deliberate bug (for example "skip the CRC comparison", "use 0x1685A as the CRC-17 polynomial", "the I2C master ignores that it lost arbitration", "swap the SPI slave's leading and trailing edges"), and runs the checks. The 18 bugs are listed in the script. They are bugs chosen by hand, so "18 of 18" means the tests are sensitive to those mistakes and says nothing about mistakes nobody thought of.

The fuzz replay catches only bugs where the decoder and encoder disagree. A bug that is the same on both sides, like a wrong table entry or a wrong polynomial, is invisible to it and is caught by the unit tests (the published CRC check values and the DLC table test).

## Not checked

- Anything on real hardware, any real bus timing, any real device.
- Bit-exactness against ISO 11898-1 (see [LIMITS.md](LIMITS.md)).
- The sensor and flash models against datasheets.
- Other compilers or targets: only gcc on x86-64 Linux was used to build and run, with clang used for clang-tidy and libFuzzer.
- Windows and macOS builds. The library itself is portable C, but `tools/vcan_demo` is Linux only and nothing here was built on those systems.
