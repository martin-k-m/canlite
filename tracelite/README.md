# tracelite

A small C++20 tool that reads CAN and I2C trace logs, turns every line into a typed event, and checks the events against timing and protocol rules: message rate, late or missing messages, missing ACK, error storms, bus-off, duplicate ids. With a DBC file it also decodes the signals in the CAN frames and reports values outside their limits.

**It reads text logs. It has never touched a CAN bus, a transceiver, an I2C part or a bus analyser.** The sample logs come from [canlite](https://github.com/martin-k-m/canlite) (a simulator I wrote earlier), one capture comes from a Linux virtual CAN interface (`vcan0`), and one is hand-written. The rules are checked by unit tests, not against real vehicle or board captures. See [docs/LIMITS.md](docs/LIMITS.md) for what it does and does not understand.

Built with Claude Code (an AI coding assistant) under Martin Muskov's direction. [EXPLAIN.md](EXPLAIN.md) explains every part in plain words.

## Try it: five commands

You need a C++20 compiler with `std::format`, CMake 3.24+ and network access once (CMake downloads the doctest header and checks its SHA-256). Tested only with gcc 15.2 and clang 21.1 on Linux (WSL2 Ubuntu); other compilers and systems are untested.

```sh
git clone https://github.com/martin-k-m/mkm-can.git && cd mkm-can/tracelite
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build -j 4
build/tracelite_tests                                          # 121 test cases
build/tracelite check --period 0x100:10ms tests/data/canlite-bus-demo.log
build/tracelite check examples/i2c-faults.trace
```

Signals: `build/tracelite decode --dbc examples/rover.dbc examples/rover.log` ([below](#decode-signals-with-a-dbc-file)). Also: `build/tracelite stats FILE`, `build/tracelite dump FILE`, `build/tracelite_bench` (benchmark), `sh scripts/check.sh` (sanitizers, format, cppcheck, clang-tidy). A file name of `-` reads standard input, so it works in a pipe. It reads all of its input before it reports anything, so give a live capture an end, for example `timeout 10 candump -L can0 | tracelite check -` (the live-capture part is untested here; only files and pipes of text were tested).

## What you will see

### A CAN bus with a fault (canlite's bus demo)

Frame `0x100` should arrive every 10 ms. Bit errors are injected until a node goes bus-off, then it recovers.

```
$ tracelite check --period 0x100:10ms tests/data/canlite-bus-demo.log
  [warning] 0.090328 can-bus-off: first error frame on can0 (class 0x88)
  [error] 0.132470 can-bus-off: error storm on can0: 10 error frames within 2.214 ms
  [warning] 0.133454 can-bus-off: node 0 on can0 is error-passive (error counters above 127)
  [critical] 0.137390 can-bus-off: can0 went bus-off: a node stopped sending after too many errors
  [info] 0.137390 can-bus-off: 34 error frames in total: 0 ACK errors, 33 protocol or bus errors, 0 other
  [info] 0.152906 can-bus-off: node 0 on can0 recovered from bus-off after 15.516 ms
  [warning] 0.153152 can-period: id 0x100 late: 32.842 ms since the last frame, expected 10.000 ms +/- 20% (about 2 frames missing) on can0
  [warning] 0.153398 can-period: id 0x100 early: 0.246 ms since the last frame, expected 10.000 ms +/- 20% on can0
  [info] 0.173294 can-duplicate-id: id 0x100: 1 frames arrived far earlier than its usual period
summary: 73 lines, 65 events (28 CAN frames, 34 error frames, 3 node state notes, 0 I2C events), 0 lines not understood; findings: 1 critical, 1 error, 4 warning, 3 info
```

The exit code is 1 because there are findings at `error` or worse (change it with `--fail-on`).

### An I2C trace with faults (hand-written, `examples/i2c-faults.trace`)

A write at 450 kHz, a write to an address nobody answers, a data byte with no START, and a log cut off mid-transaction.

```
$ tracelite check examples/i2c-faults.trace
  [warning] 0.000200 i2c-timing: bytes 20 us apart imply an SCL of 450 kHz, above the 400 kHz limit
  [error] 0.001090 i2c-ack: no device answered address 0x50 (W): the address byte was NACKed
  [error] 0.002000 i2c-protocol: data byte with no START before it
  [info] 0.003180 i2c-ack: 1 NACKed addresses and 0 refused write bytes in total
  [warning] 0.003180 i2c-protocol: i2c0: the log ends inside a transaction (no STOP): cut off?
summary: 13 lines, 12 events (0 CAN frames, 0 error frames, 0 node state notes, 12 I2C events), 0 lines not understood; findings: 0 critical, 2 error, 2 warning, 1 info
```

The clean canlite sensor trace (`tests/data/canlite-i2c-sensor.trace`) gives `no findings` and exit code 0.

### Statistics

```
$ tracelite stats tests/data/canlite-bus-demo.log
  CAN ids:
    iface  id          frames  len     mean gap     min gap      max gap      std dev
    can0   0x100           17  8         10815.1 us     246.0 us   32842.0 us   6363.8 us
    can0   0x7E0            4  8           422.7 us     330.0 us     472.0 us     80.3 us
    can0   0x7E8            7  8           364.3 us     228.0 us     794.0 us    230.9 us
```

`--format json` prints the findings as JSON for other tools. `dump` prints each event in a typed form.

## Decode signals with a DBC file

A DBC file says which bits of which CAN message are which signal. `examples/rover.dbc` describes a small rover bus (motor speeds, battery, wheel encoders). **It is made up**: the ids, scaling and limits were invented for this demo, and `examples/rover.log` was encoded from chosen values with cantools. No robot was involved.

```
$ tracelite decode --dbc examples/rover.dbc examples/rover.log
  0.000000 can0 Heartbeat.Counter = 1
  ...
  0.101000 can0 MotorStatus.MotorCurrent = 42.5 A  <-- outside [0|40]
  0.102000 can0 BatteryStatus.PackVoltage = 19.2 V  <-- outside [19.8|25.2]
  ...
  [error] 0.101000 can-signal-range: MotorStatus.MotorCurrent = 42.5 A is outside [0|40] on can0
  [error] 0.102000 can-signal-range: BatteryStatus.PackVoltage = 19.2 V is outside [19.8|25.2] on can0
  [info] 0.202000 can-signal-range: BatteryStatus.PackVoltage on can0: 2 of 5 values were outside [19.8|25.2]
  [warning] 0.402000 can-signal-length: BatteryStatus has 4 data bytes on can0, the DBC says 6: 1 of its 3 signals cannot be decoded
summary: 20 lines, 14 frames decoded, 1 with an id not in the DBC, 40 values (3 outside their range), 0 lines not understood; findings: 0 critical, 2 error, 1 warning, 1 info
```

The exit code is 1 when a value is outside its `[min|max]` (change it with `--fail-on`). `--format json` gives each value with its raw number.

Supported: `BO_` and `SG_` lines, start bit, length 1 to 64, Intel and Motorola byte order, signed and unsigned, factor, offset, `[min|max]`, units, 11-bit and 29-bit ids, CAN-FD sizes up to 64 bytes. Refused with the line number, so that nothing is decoded wrongly: multiplexed signals, floating point signals, messages over 64 bytes. [docs/LIMITS.md](docs/LIMITS.md) has the full list.

### Checked against cantools

[cantools](https://github.com/cantools/cantools) is a widely used Python library that does the same job and shares no code with tracelite. `scripts/cantools_compare.py` writes random DBC files and random frames, decodes them with both, and compares the raw and the scaled value of every signal. Every second DBC file is written out again by cantools first, so the parser also meets a second DBC writer. CI reruns it.

```sh
python3 -m venv .venv && .venv/bin/pip install -r scripts/requirements.txt
.venv/bin/python scripts/cantools_compare.py --plant --results docs/dbc-compare.json
python3 scripts/dbc_figure.py
```

One run: 1,000 DBC files, 7,884 signals, 236,940 frames (19,169 of them shorter than the DBC says), every length from 1 to 64 bits in both byte orders, signed and unsigned.

| Build | Signal decodes | Disagree with cantools |
|---|---|---|
| As committed | 442,202 | 0 |
| Planted bug: Motorola bits mirrored inside each byte | 442,202 | 206,426 |
| Planted bug: sign extension only below 32 bits | 442,202 | 53,753 |

The raw values of the committed build are all identical to cantools'. 4,774 scaled values differ only in the last digits (within 1e-12 relative), all from signals of 49 bits or more; tracelite computes them in `double`. The range findings on 135,103 of the values were also checked against exact fractions: 0 wrong.

![Three grids, one per build: the committed code agrees with cantools at every signal length; each planted bug shows up in red](docs/dbc-compare.svg)

This shows that the two decoders agree on these generated inputs. It does not show that either is right for a real vehicle, and no DBC file from a real vehicle or robot was tried.

## The rules

| Rule | Reports |
|---|---|
| `time-order` | a timestamp that goes backwards |
| `can-rate` | more than COUNT frames of one id inside WINDOW (`--rate 0x100:10/50ms`) |
| `can-period` | an id arriving late, early or not at all against an expected period (`--period 0x100:10ms:20`) |
| `can-bus-off` | error frames, error storms, error-passive and bus-off notes, recovery time |
| `can-duplicate-id` | an id that looks periodic but changes length or format, or seems to be sent by two nodes (a heuristic; see limits) |
| `i2c-ack` | an address nobody answers, a write byte the device refuses |
| `i2c-protocol` | data with no START, empty transactions, a log that ends mid-transaction |
| `i2c-timing` | bytes closer together than a 400 kHz clock allows, bytes much slower than the rest (clock stretching) |
| `can-signal-range` | a decoded value outside its DBC `[min|max]` (`decode` only) |
| `can-signal-length` | a frame shorter than the DBC says (`decode` only) |

Severity is `info`, `warning`, `error` or `critical`.

## Numbers

All measured on 21 December 2026 on one laptop (Intel Core Ultra 9 285H, WSL2 Ubuntu), gcc 15.2.0, optimised build, 1,000,000 lines, best of 5 runs. Your numbers will differ.

| What | Result |
|---|---|
| Parse CAN lines | 0.101 s, 9.94 M lines/s, 312 MB/s |
| Parse CAN and I2C lines | 0.097 s, 10.26 M lines/s |
| Parse and run every rule | 0.345 s, 2.90 M lines/s, 91 MB/s |
| Sliding window of the last N timestamps: `RingBuffer` vs `std::deque` | 2075 vs 773 M items/s (2.7x) |

The ring buffer number is a micro-benchmark of one access pattern, not a general claim. Run `build/tracelite_bench` to repeat it.

Tests: 121 test cases, 16,311 assertions, run under AddressSanitizer and UBSan and in an optimised build. See [docs/QA.md](docs/QA.md) for the fuzzing run and the lint results.

## Layout

```
include/tracelite/   headers: events, result, ring_buffer, parse, finding, rules, stats, checker, dbc, decode, report, cli
src/                 parser, rules, statistics, DBC reader, signal decoding, report, command line
tests/               doctest tests and the three canlite sample logs (tests/data)
scripts/             lint, coverage, mutation check, comparison with cantools and its figure
bench/               benchmark
fuzz/                libFuzzer targets (need clang)
examples/            a hand-written I2C trace with faults; a made-up rover DBC file and log
docs/                LIMITS.md, DESIGN.md, QA.md
```

C++20 features used on purpose: `std::variant` for events, concepts for the `Rule` and `RingItem` types, `constexpr` ring buffer, `std::from_chars` and `std::string_view` for parsing without copies, `std::format`, ranges algorithms, and a rule list held in a `std::tuple` so there are no virtual calls. [docs/DESIGN.md](docs/DESIGN.md) says why.

## License

MIT. See [LICENSE](LICENSE).
