# Limits: what tracelite does and does not do

Read this before trusting a result.

## It reads text, nothing else

- tracelite reads log files. It was never run against a live bus, a real CAN transceiver, a real I2C part or a bus analyser.
- The inputs it was tested on are: three logs from canlite (a simulator), one `candump -L` capture of a Linux virtual CAN interface (`vcan0`) running the kernel's ISO-TP, and one hand-written I2C trace with faults (`examples/i2c-faults.trace`). None is a recording of a real vehicle or board.
- The rules were checked by unit tests written from the rules' own definitions. No real-world capture has been used to check that the rules are right. Expect false alarms and misses on real logs.

## Formats it understands

| Format | Example | Notes |
|---|---|---|
| candump `-L` | `(0.010302) can0 100#0155000000000000` | classic frames, CAN-FD (`ID##F...`), remote frames (`ID#R`), 11-bit and 29-bit ids |
| Linux error frames | `(0.090328) can0 20000088#0000000000000000` | only the class bits (ACK `0x20`, bus-off `0x40`, protocol `0x08`, bus error `0x80`, restarted `0x100`) are used |
| canlite state notes | `# (0.133454) can0 node 0 is now bus-off` | a comment line in canlite's own style; other comments are ignored |
| canlite I2C trace | `0.000092 i2c0 ADDR 48 W ACK` | bare hex bytes, event time is the end of the 9th clock |

- The other candump formats (`-l` file logs with `candump-` headers, the default human-readable `-a` view, `-t` timestamp modes other than absolute) are **not** supported. A line it cannot read is counted as "not understood" and makes `check` exit with 1.
- Timestamps are read to the microsecond. Digits after the sixth are dropped, not rounded.
- Frames from different interfaces are tracked separately by interface name.
- The whole input is read into memory before the first line is checked. There is no streaming: nothing is reported until the input ends, and memory grows with the size of the log. Node numbers exist only in canlite's notes; a real candump log does not say which node sent a frame.

## Rules that are heuristics

- **`can-duplicate-id`** cannot see who sent a frame. It guesses. An id is judged only if it looks periodic (after 8 gaps, the largest gap is at most twice the median and the smallest is at least half the median). It then reports a change of data length or frame format, and "suspected two senders" when many frames arrive far earlier than the learned period. An event-driven id, an id that changes its rate, or a log that starts mid-burst can confuse it. The unit tests include a kernel ISO-TP capture where an early version gave false positives; the fix was to judge only periodic ids.
- **`i2c-timing`** works from event times only. A "too fast" report means two bytes ended closer together than 9 clocks at the limit; it is an estimate of the clock, not a measurement. "Clock stretching" is a guess from a byte much slower than the typical byte.
- **`can-period`** needs you to say what the period is. It does not learn it.
- A trace that does not start at bus idle (cut from the middle of a recording) can produce a first-transaction finding that is only an artifact of the cut.

## Not modelled

- No bit-level CAN checks (stuffing, CRC, ACK slot): a log holds whole frames.
- No bus load or arbitration analysis.
- No ISO-TP, UDS, J1939, CANopen or any protocol above the frame. ISO-TP frames show up as ordinary frames.
- No SPI. (canlite has SPI, tracelite does not read it.)
- DBC signal decoding is in the `decode` command only; `check` and `stats` do not read DBC files (see below).
- No live capture: it reads files and standard input, it does not open a socket.
- Single thread. Memory for the CAN rules grows with the number of different ids and interfaces, not with log length; the findings list grows with the number of problems. Only `time-order` limits itself (it stops after five reports); the other rules do not cap a flood of findings.

## DBC decoding (`decode`)

- Only `BO_` (message) and `SG_` (signal) lines are used. Value tables (`VAL_`), comments and attributes are skipped, so an enumeration prints as a number.
- **The whole file is refused**, with a line number, if it has: multiplexed signals (`M`, `m0`), extended multiplexing (`SG_MUL_VAL_`), floating point signals (`SIG_VALTYPE_`), a message longer than 64 bytes (some J1939 files), more than 512 signals in one message, a `[min|max]` with min above max, or a signal that does not fit in its message.
- Overlapping signals are accepted and each is decoded. cantools' strict mode refuses them.
- Outside a `BO_` block, a line it does not know is skipped without a message. So a damaged `BO_` keyword is only noticed because the `SG_` lines under it are then outside a block.
- The DBC applies to every interface in the log. There is no way to give one DBC per bus.
- The physical value is a `double`. Above 2^53 (long signals) it is rounded; the `raw` field in JSON output is exact.
- The range check is done in `double` with a tolerance of 1/1000 of a step (the factor). A `[0|0]` means no range, as in cantools. So a signal whose real range is exactly zero is never reported.
- A finding is made when a signal leaves its range, not for every frame it stays outside; the total comes at the end.
- A unit that is not valid UTF-8 is read as Latin-1. Control characters become `?`.
- **Not verified against real DBC files.** The comparison with cantools uses DBC files written by the test script and by cantools itself, and the only other one is the made-up `examples/rover.dbc`. Files from Vector tools or real vehicles and robots may use forms this parser has never seen.

## Numbers

- Benchmark figures in the README are from one machine, one run of the benchmark with synthetic generated lines (20 ids, 1 to 8 data bytes, 1% error frames). Real logs may be faster or slower. They are not a promise.
- The fuzz result is a count of inputs that did not crash it. It is not a proof that no bug exists.

## Platform

- Built and tested with gcc 15.2 and clang 21.1 on Linux (WSL2 Ubuntu on an Intel laptop). macOS, Windows and other compilers are untested.
- It needs `std::format` and C++20 ranges, so older compilers will not build it.
