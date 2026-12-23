# Design

How the pieces fit, and why each choice was made.

```
text line --parse_line--> Result<optional<Event>> --> Checker (a tuple of rules) --> FindingSink --> report
                                                  \-> StatsRule (counts and gaps per id)
```

## Events: `std::variant`

`Event` is `std::variant<CanFrame, CanError, NodeStateNote, I2cEvent>` (`events.hpp`). Each is a plain struct with a timestamp (`std::chrono::microseconds`) and an interface name. A variant is a closed list: the compiler knows every case, so a rule that handles a kind of event uses `std::get_if` and the rest are skipped, with no base class and no heap allocation per event. `Name` is a small fixed-size string (no allocation) used for interface names so it can be a map key.

## Parsing: no copies, no exceptions

`parse_line` takes a `std::string_view` and cuts it into tokens with `std::from_chars`, which neither allocates nor throws and does not depend on the locale. The result is `Result<optional<Event>>`:

- an event: the line was understood;
- an empty optional: the line is a comment or blank and is skipped on purpose;
- a `ParseError` with a message: the line is not understood.

`Result<T>` (`result.hpp`) is a small stand-in for `std::expected`, which C++20 does not have. It holds a value or a `ParseError` in a `std::variant`. Errors are values, so a damaged line never stops the run; the summary counts them and keeps the first 100 messages.

`parse_text` walks a whole buffer and calls a sink function for each event. The sink is any callable that takes `const Event &` (the `EventSink` concept), so tests can collect events into a vector and the CLI can feed them straight into the checker.

## Rules: a concept and a tuple, not a base class

A rule is any type with a `name`, `on_event(const Event &, FindingSink &)` and `finish(FindingSink &)` (the `Rule` concept in `rules.hpp`). `Checker<Rs...>` keeps the rules in a `std::tuple` and calls each one with a fold expression:

```cpp
std::apply([&](auto &...rule) { (rule.on_event(event, sink_), ...); }, rules_);
```

The compiler sees every rule type, so calls can be inlined and there is no virtual call or per-event allocation. Adding a rule means writing the struct and adding its name to the `DefaultChecker` list. The cost is that the list is fixed at compile time. That is fine here: the set of rules is the product.

Why not virtual functions? They would work and be simpler to read. The tuple version is a deliberate exercise in C++20 templates and concepts. It was not benchmarked against a virtual-function version, so there is no speed claim; this choice is about learning, not need.

## Ring buffer: `RingBuffer<T, N>`

A fixed-capacity circular buffer (`ring_buffer.hpp`): an array, a head index and a size, no heap. `push` drops the oldest item when full. It is `constexpr` (tests check it with `static_assert`), constrained by the `RingItem` concept (default-constructible and copyable) and has a forward iterator so `std::ranges` code can read it. It is used where a rule needs "the last N things": the timestamps for the rate rule and the last 16 gaps for the duplicate-id rule. The benchmark compares it with `std::deque` for the sliding-window pattern only.

## Statistics

`RunningStats` uses Welford's method: one pass, no stored samples, and it stays accurate where the textbook formula (sum of squares minus square of the sum) loses digits. `StatsRule` keeps one per CAN id and interface.

## Output

`report.cpp` makes the text and JSON output with `std::format`. The JSON is written by hand with a small escape function, and the CLI tests contain a strict JSON syntax checker so a mistake in quoting fails a test.

## The command line is a function

`run_cli(args, in, out, err)` takes the arguments and three streams and returns the exit code. `main` only converts `argv`. Tests call `run_cli` with string streams, so the whole command line is tested without starting a process. Exit codes: 0 fine, 1 findings at or above `--fail-on` (or lines not understood), 2 usage error or unreadable file.

## DBC decoding: two small files

`dbc.cpp` reads the file and `decode.cpp` reads the frames, so the part that handles text never touches bits and the part that handles bits never touches text.

The DBC reader cuts the file into statements (a line, or several lines when a quoted comment runs on) and reads each with a `Cursor` that has four operations: a word, one expected character, a number, a quoted string. No regular expressions, so each error message can say what was expected. A line it does not know is skipped, except inside a message block, where it is an error: a damaged `SG_` line must not make a signal silently disappear.

`extract_raw` collects one bit per loop turn. Loading the bytes into a 64-bit word and shifting once would be faster, but CAN FD frames are up to 512 bits and the loop reads the same way as the definition of the two byte orders. Decoding speed was not measured.

The range finding is made when a value leaves its range, not once per frame, so a signal stuck out of range gives one line and a total instead of thousands of lines.

The check against cantools is described in the README and `scripts/cantools_compare.py`.

## Build and quality

- `-Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion -Wold-style-cast ... -Werror` on our code only (`gcc` adds `-Wuseless-cast`).
- `TRACELITE_SANITIZE=ON` builds with AddressSanitizer and UBSan; `scripts/check.sh` runs everything.
- doctest 2.4.11 is downloaded by CMake at configure time and checked against a pinned SHA-256.
- clang-tidy runs with a broad check list and warnings as errors; cppcheck and clang-format run in the same script. Two kinds of cppcheck style notes are silenced on purpose (the implicit constructors of `Result`, and `finish` in rules that have nothing to do at the end), each with an inline comment.
