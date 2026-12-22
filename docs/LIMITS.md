# Limits: what tracelite does and does not do

Read this before trusting a result.

## It reads text, nothing else

- tracelite reads log files. It was never run against a live bus, a real CAN transceiver, a real I2C part or a bus analyser.
- The inputs it was tested on are: three logs from canlite (a simulator), one `candump -L` capture of a Linux virtual CAN interface (`vcan0`) running the kernel's ISO-TP, and one hand-written I2C trace with faults (`examples/i2c-faults.trace`). None is a recording of a real vehicle or board.
- The rules were checked by unit tests (95 test cases) written from the rules' own definitions. No real-world capture has been used to check that the rules are right. Expect false alarms and misses on real logs.

## Formats it understands

| Format | Example | Notes |
|---|---|---|
| candump `-L` | `(0.010302) can0 100#0155000000000000` | classic frames, CAN-FD (`ID##F...`), remote frames (`ID#R`), 11-bit and 29-bit ids |
| Linux error frames | `(0.090328) can0 20000088#0000000000000000` | only the class bits (ACK `0x20`, bus-off `0x40`, protocol `0x08`, bus error `0x80`) are used |
| canlite state notes | `# (0.133454) can0 node 0 is now bus-off` | a comment line in canlite's own style; other comments are ignored |
| canlite I2C trace | `0.000092 i2c0 ADDR 48 W ACK` | bare hex bytes, event time is the end of the 9th clock |

- The other candump formats (`-l` file logs with `candump-` headers, the default human-readable `-a` view, `-t` timestamp modes other than absolute) are **not** supported. A line it cannot read is counted as "not understood" and makes `check` exit with 1.
- Timestamps are read to the microsecond. Digits after the sixth are dropped, not rounded.
- Frames from different interfaces are tracked separately by interface name. Node numbers exist only in canlite's notes; a real candump log does not say which node sent a frame.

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
- No DBC files, no signal decoding.
- No live capture: it reads files and standard input, it does not open a socket.
- Single thread. Memory for the CAN rules grows with the number of different ids and interfaces, not with log length; the findings list grows with the number of problems. Only `time-order` limits itself (it stops after five reports); the other rules do not cap a flood of findings.

## Numbers

- Benchmark figures in the README are from one machine, one run of the benchmark with synthetic generated lines (20 ids, 1 to 8 data bytes, 1% error frames). Real logs may be faster or slower. They are not a promise.
- The fuzz result is a count of inputs that did not crash it. It is not a proof that no bug exists.

## Platform

- Built and tested with gcc 15.2 and clang 21.1 on Linux (WSL2 Ubuntu on an Intel laptop). macOS, Windows and other compilers are untested.
- It needs `std::format` and C++20 ranges, so older compilers will not build it.
