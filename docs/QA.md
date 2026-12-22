# QA log

What was run, when, and what it found. All on 21 December 2026, on one laptop (Intel Core Ultra 9 285H, WSL2 Ubuntu), gcc 15.2.0 and clang 21.1.8. Everything is host-side software testing; nothing here involves hardware.

| Check | Result |
|---|---|
| Unit tests, AddressSanitizer + UBSan, Debug | 95 test cases, 15,864 assertions, 0 failed |
| Unit tests, optimised build (`-O3`, warnings as errors) | 95 test cases, 15,864 assertions, 0 failed |
| Warnings as errors, gcc | clean (`-Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion -Wold-style-cast` and more, see CMakeLists.txt) |
| Compiles with clang 21 | the library, command line and fuzz target do; the unit tests were run with gcc only |
| clang-format | clean |
| cppcheck 2.19 (warning, style, performance, portability) | clean, with two kinds of style note silenced inline on purpose |
| clang-tidy (broad check list, warnings as errors) | clean on `src/` and `bench/` (headers are checked through them) |
| libFuzzer, first run | 443,315 inputs in 91 s, no crash, hang or sanitizer report |
| libFuzzer, second run (5 minutes, starting from the first run's corpus) | 2,127,241 more inputs in 301 s (about 7,000 per second), no crash, hang or sanitizer report |
| Fuzz corpus after merging | 1,942 files that each add coverage; not committed to the repository (the three sample logs in `tests/data` are the seeds) |
| Benchmark | see the README; one machine, synthetic input |

## What the tests cover

- `test_parse.cpp` (20 cases): every candump variant (classic, FD, remote, error frames, 11-bit and 29-bit ids), canlite's state notes, I2C lines, bad input of many kinds, a round trip of 5,000 random frames (print then parse gives the same frame), 20,000 randomly damaged lines (no crash), and the three canlite sample logs parse with 0 lines not understood, and `read_all` returns every byte across chunk sizes.
- `test_rules.cpp` (37 cases): each rule with a log that should trigger it and one that should not, including edge cases (exactly at the limit, a log that never contains the id).
- `test_cli.cpp` (14 cases): arguments, exit codes, standard input, JSON output checked by a strict syntax checker, unreadable files.
- `test_ring_buffer.cpp` (7 cases): `constexpr` use checked by `static_assert`, wrap-around, iterator requirements.

## What was found along the way

- The first version of `can-duplicate-id` reported false positives on a capture from the Linux kernel's ISO-TP (ids that are not periodic at all). It now judges only ids that look periodic. This is a heuristic, and `docs/LIMITS.md` says so.
- clang-tidy asked for a number of changes (ranges algorithms, pass-by-value, const-correctness, a raw string, `noexcept` on a function that can allocate) and all were made.
- clang refused `-Wuseless-cast` (a gcc-only option); it is now added only for gcc.
- cppcheck's `noExplicitConstructor` on `Result` and `functionStatic` on three empty `finish` functions are deliberate and suppressed inline.

## Not done

- No test against a capture from a real vehicle or board.
- Not run on macOS, Windows or with compilers other than gcc 15.2 and clang 21.1 (GitHub Actions builds and tests with gcc 14 and clang 18, sanitizer and release, on ubuntu-24.04; all four jobs passed on the last push. Its first run failed on gcc 14 because of a false `-Wnull-dereference` warning inside libstdc++, fixed by reading input in chunks).

## Coverage and mutation testing (added 22 Dec 2026)

- **Line coverage:** `scripts/coverage.sh` (gcc and gcov, headers merged over all translation units): 99.5% of 1,252 lines in `src/` and `include/tracelite/`. The first run, before any test was added, gave 95.7%, with `src/events.cpp` at 41.7% and `src/report.cpp` at 84.2%. Tests were added for the paths it showed (the I2C and CAN-FD output of `dump`, the "more lines not understood" line, bad option values, the enum `to_string` functions, JSON escapes). What is left (about 7 lines) is defensive code that cannot be reached from the command line, for example the `return "unknown"` after an exhaustive switch in `to_string` of an id kind and a failed read of a standard stream. Coverage says a line ran, not that its result was checked.
- **Mutation testing:** `scripts/mutation.py` plants 23 hand-chosen bugs one at a time (comparison boundaries and constants in the rules, the parser, the statistics and the ring buffer) and runs the unit tests. **First run: 13 caught, 10 not caught.** The ten were real holes: no test failed when the silence limit, the error-storm count or window edge, the duplicate-id period limits, the "far too early" fraction, the minimum early frames, the I2C stretching window or the 11-bit id limit were changed. One more mutant did not compile. A mutant that made the ring buffer index ignore its start made the tests loop forever, which the script now counts as caught after 60 seconds. Tests for each hole were added (7 test cases). **Second run: 23 caught, 0 not caught.** One candidate (raising the 29-bit id limit) was dropped as an equivalent mutant: ids from 0x20000000 up carry the error-frame flag and never reach that comparison.
- What 23 of 23 means: the tests are sensitive to these 23 mistakes. It says nothing about mistakes nobody listed.
- The check script (`scripts/check.sh`: sanitizer build and tests, optimised build, clang-format, cppcheck, clang-tidy) passed on 22 Dec after the new tests.
