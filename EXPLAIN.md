# EXPLAIN: tracelite in plain words

How tracelite works, in plain words. Claude Code (an AI assistant) wrote the code under Martin Muskov's direction.

## The one-minute version

CAN and I2C are two ways small chips talk to each other (cars use CAN, sensors on a board use I2C). When something goes wrong, engineers record a log: one text line per message. tracelite reads such a log, turns each line into a typed object (an "event"), and checks the events against rules: "this message should come every 10 ms", "nobody answered this address", "too many error frames in a row".

It can also read a DBC file (the usual description of which bits of which CAN message mean what) and print the signal values in a log, such as "battery voltage = 24.6 V", with a finding when a value is outside its limits.

It reads text files only. It was never connected to a real bus. The logs it was tested on come from the simulator in canlite (canlite), a Linux virtual CAN interface, and one trace written by hand.

## The picture

```
a text line
    |  parse_line (parse.cpp)
    v
an Event: CanFrame, CanError, NodeStateNote or I2cEvent
    |  Checker feeds it to every rule (checker.hpp, rules.cpp, stats.cpp)
    v
Findings (info, warning, error, critical)
    |  report.cpp
    v
text or JSON, plus an exit code
```

## File by file

| File | What it is for | Worth knowing |
|---|---|---|
| `events.hpp`, `events.cpp` | The event types: a CAN frame, a CAN error frame, a note that a node changed state, an I2C event. `Event` is a `std::variant` of those four. | A variant holds exactly one of a fixed list of types. The compiler knows the list, so there are no base classes and no allocation. |
| `result.hpp` | `Result<T>`: a value or a `ParseError`. | C++20 has no `std::expected`, so this is a small copy of the idea. Errors are returned, not thrown, so one bad line cannot stop the run. |
| `parse.hpp`, `parse.cpp` | Turn a line into an event. | Uses `std::from_chars` (fast, no allocation, no locale) and `std::string_view` (look at the text without copying it). A whole token must be a number: `12x` is rejected. |
| `ring_buffer.hpp` | `RingBuffer<T, N>`: the last N items in a fixed array. | When full, the oldest item is dropped. Used for "the last N timestamps". It works at compile time (`constexpr`) and the tests prove it with `static_assert`. |
| `finding.hpp` | A finding (severity, time, rule name, message) and the list of them. | The list is sorted by time at the end, because some rules only report at the end of the log. |
| `rules.hpp`, `rules.cpp` | The checks (below). | A rule is anything with a `name`, `on_event` and `finish` (a C++20 concept called `Rule`). No base class. |
| `stats.hpp`, `stats.cpp` | Counts and timing per CAN id and per I2C address. | Uses Welford's method for mean and spread: one pass, no stored samples, and it stays accurate. |
| `checker.hpp` | Holds the rules in a `std::tuple` and gives each event to each rule. | No virtual calls: the compiler knows every rule type. Adding a rule is one line in a list. |
| `dbc.hpp`, `dbc.cpp` | Reads a DBC file: the `BO_` (message) and `SG_` (signal) lines. | A small hand-written parser that reads each line left to right. Bad input gives a line number and a reason. |
| `decode.hpp`, `decode.cpp` | Takes the bytes of a frame and produces signal values and findings. | `extract_raw` is about 20 lines: collect the bits one at a time, then sign extend. |
| `report.hpp`, `report.cpp` | Prints findings, statistics and decoded values as text or JSON. | JSON is written by hand; the tests contain a strict JSON checker so bad quoting would fail a test. |
| `cli.hpp`, `cli.cpp`, `main.cpp` | The command line. | `run_cli` is a plain function taking streams, so tests can call it without starting a process. `main` is three lines. |
| `tests/` | 113 doctest test cases. | Includes a round-trip test (5,000 random frames printed and parsed back) and a test that feeds 20,000 damaged lines and checks nothing crashes. |
| `bench/bench.cpp` | Timing of the parser, the parser with rules, and ring buffer vs `std::deque`. | Reports the CPU and compiler, takes the best of 5 runs, prints a checksum so the compiler cannot delete the work. |
| `fuzz/fuzz_parse.cpp` | A libFuzzer target: random bytes go through the parser and every rule. | It aborts if the parser breaks its own promises (for example a classic frame with more than 8 bytes). |
| `fuzz/fuzz_dbc.cpp` | The same for the DBC reader: random bytes are offered as a DBC file. | Whatever loads is then decoded from a frame of exactly the message's size, so a read past the end is caught. |
| `scripts/cantools_compare.py` | Compares our decoding with the Python library cantools on random DBC files and frames. | The reference shares no code with us, and planted bugs show the comparison can fail. |

## The rules, one by one

- **`time-order`**: a timestamp earlier than the one before it. Logs from two sources merged badly look like this.
- **`can-rate`**: you say "id 0x100, at most 10 frames in 50 ms". It keeps the last 11 timestamps in a ring buffer and compares the oldest with the newest.
- **`can-period`**: you say "id 0x100 every 10 ms, 20% tolerance". A gap more than 12 ms is "late" (and says how many frames are probably missing); less than 8 ms is "early". At the end of the log it also reports an id that never appeared or that stopped.
- **`can-bus-off`**: reads the Linux error-frame ids and canlite's state notes. Reports the first error frame, an error storm (10 error frames within 5 ms by default), error-passive, bus-off (critical) and how long recovery took.
- **`can-duplicate-id`**: a heuristic. It cannot see who sent a frame, so it learns which ids are periodic, then reports a change in data length or frame format, or many frames far earlier than usual ("suspected two senders"). It is the weakest rule and the README says so.
- **`i2c-ack`**: an address that nobody ACKed (error), a write byte refused, a master that keeps reading after a NACK, a master that ACKs the last byte of a read (it should NACK it).
- **`i2c-protocol`**: a data byte with no START, an empty START/STOP pair, a log that ends inside a transaction.
- **`i2c-timing`**: bytes closer together than 9 clocks at 400 kHz allow (the limit is an option), and a byte much slower than the typical one, which hints at clock stretching.

## Words used

- **CAN error frame / bus-off.** A CAN node counts its own errors. Too many and it goes "error-passive", then "bus-off", where it stops sending until it recovers. canlite simulates this; Linux reports it as special frames whose id has the top bits set (`0x20000000` and a class).
- **ACK / NACK in I2C.** After each byte, the receiver pulls the line low (ACK) to say "got it". Staying high is a NACK. A NACK on the address byte means no device lives at that address.
- **Clock stretching.** An I2C slave may hold the clock line low to say "wait". In a log it shows up only as a slow byte, which is why the rule is a guess.
- **`std::variant` vs inheritance.** A variant is a closed list of types known at compile time and stored inline. Inheritance is open (anyone can add a subclass) and needs pointers and virtual calls. Here the event kinds are a fixed list, so a variant fits.
- **RAII.** Resources (memory, files) are owned by objects and released by their destructors. Here: `std::vector`, `std::string` and `std::ifstream` own everything, there is no `new` or `delete`, and the sanitizer runs found no leaks.
- **Concepts.** A named requirement on a template type. `Rule` and `RingItem` say what a type must offer, and the compiler gives a short error if it does not.
- **Why `-Werror` and sanitizers?** Warnings become errors so none are left to rot. AddressSanitizer finds memory mistakes and UBSan finds undefined behaviour while the tests run.

## Decoding signals with a DBC file

A CAN frame is an id and up to 8 bytes (64 for CAN FD). The bytes mean nothing by themselves. A **DBC file** says what they mean:

```
BO_ 513 BatteryStatus: 6 Power
 SG_ PackVoltage : 7|16@0+ (0.001,0) [19.8|25.2] "V" Computer
```

Message 513 (0x201) is 6 bytes long. `PackVoltage` starts at bit 7, is 16 bits long, `@0` means Motorola (big endian) and `+` means unsigned. The physical value is `raw * 0.001 + 0`, its limits are 19.8 to 25.2 and its unit is volts.

**Bit numbers.** Bit `n` is bit `n % 8` of byte `n / 8`. So bit 0 is the lowest bit of byte 0, bit 7 the highest bit of byte 0, and bit 8 the lowest bit of byte 1.

**Intel (`@1`, little endian).** The start bit is the signal's lowest bit. Take bits `start`, `start + 1`, `start + 2` and so on.

**Motorola (`@0`, big endian).** The start bit is the signal's highest bit. Go down inside the byte (7, 6, ... 0), then jump to bit 7 of the next byte. From bit 0 of one byte to bit 7 of the next is `+15` in bit numbers.

**Worked example.** Frame `201#60180334A200`. `PackVoltage` starts at bit 7, so it is all of byte 0 and then all of byte 1: `0x6018` = 24600. Times 0.001 is 24.6 V.

**Signed values** use two's complement. If the top bit of the signal is 1, fill every higher bit of the 64-bit number with 1. A 12-bit `0x800` becomes -2048.

### Choices in the decoder

- **Range check tolerance.** Floating point cannot store 0.1 exactly, so `3 * 0.1` is `0.30000000000000004`, which is "above" a maximum of 0.3. Values only move in steps of the factor, so a value has to pass a limit by more than a thousandth of a step before it is reported.
- **Short frames.** The signals that are completely inside the frame are decoded, the others are left out, and there is one warning per message. Reading past the end would give bytes that were never sent.
- **Multiplexed and floating point signals are refused.** Decoding them as plain integers would give numbers that look reasonable and are wrong. An error with the line number is safer.
- **Sign extension.** Bit `n - 1` of an n-bit value is its sign. If it is set, the number is OR-ed with all ones shifted left by `n`. The 64-bit case is skipped: there is nothing above bit 63, and shifting a 64-bit number by 64 is undefined behaviour in C++.
- **Raw and physical value.** The raw value is a `uint64_t` and is exact for every length. The physical value needs a fraction, so it is a `double`, which holds whole numbers exactly only up to 2^53. For longer signals the printed value is rounded and the `raw` field in the JSON output is the exact one.
- **Broken DBC files.** Errors are returned as values with a line number, not thrown. A test damages the example file 20,000 times at random and a libFuzzer target feeds random bytes, both under AddressSanitizer and UBSan, which stop on a read outside a buffer. That is evidence, not a proof.
- **The check against cantools.** tracelite's output is compared with the cantools library, which shares no code with it, on random DBC files and frames. Then two bugs are planted on purpose and the comparison has to report them. This shows that the two agree on these inputs. It does not show that either matches a particular vehicle.

## Try it

1. Build and run the tests (commands in the README).
2. `build/tracelite check --period 0x100:10ms tests/data/canlite-bus-demo.log`. Find the bus-off line and the "late" line. Open the log and find the same moment.
3. `build/tracelite check examples/i2c-faults.trace`. Open the file and match each finding to the line that causes it.
4. Edit `examples/i2c-faults.trace`: change a `NACK` to `ACK`, run again, and see the finding disappear.
5. Open `include/tracelite/rules.hpp`, find `CanPeriodRule`, then `src/rules.cpp`, and read `CanPeriodRule::on_event`. It is about 30 lines.
6. `build/tracelite decode --dbc examples/rover.dbc examples/rover.log`. Find the three values marked `<-- outside`. Decode the first `BatteryStatus` frame by hand and check it against the output.
7. In `examples/rover.dbc`, change `PackVoltage`'s minimum from 19.8 to 19.0 and run it again.
