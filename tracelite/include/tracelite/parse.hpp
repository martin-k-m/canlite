// Turning text lines into typed events.
//
// Two formats are understood, and the format is picked per line, so a log may mix them:
//
//   CAN, candump -L style:     (12.345678) can0 123#DEADBEEF
//                              (12.345678) can0 1ABCDE01#A0A1        29-bit id: 8 hex digits
//                              (12.345678) can0 321#R                remote frame
//                              (12.345678) can0 456##1AABB           FD frame, flags digit first
//                              (12.345678) can0 20000088#0000...     error frame
//   node state comment:        # (12.345678) can0 node 0 is now bus-off
//   I2C trace, one line per event (see docs/TRACE-FORMAT.md):
//                              0.000092 i2c0 ADDR 48 W ACK
//
// Other comments (lines starting with '#') and blank lines are skipped.
#ifndef TRACELITE_PARSE_HPP
#define TRACELITE_PARSE_HPP

#include <concepts>
#include <cstddef>
#include <istream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "tracelite/events.hpp"
#include "tracelite/result.hpp"

namespace tl {

// An empty optional means "this line is fine but carries no event" (a comment or a blank line).
using ParsedLine = Result<std::optional<Event>>;

[[nodiscard]] ParsedLine parse_line(std::string_view line, std::size_t line_number = 0);

struct ParseSummary {
    std::size_t lines{0};
    std::size_t events{0};
    std::size_t skipped{0}; // comments and blank lines
    std::size_t error_count{0};
    std::vector<ParseError> errors; // the first kMaxStoredErrors only
    static constexpr std::size_t kMaxStoredErrors = 100;
};

// Anything that can be called with a const Event& and returns nothing useful.
template <typename F>
concept EventSink = std::invocable<F &, const Event &>;

// Parse a whole text. Calls sink(event) for each event, in file order. Lines that do not
// parse are counted and the first few are kept; parsing continues after them.
template <EventSink F> ParseSummary parse_text(std::string_view text, F sink) {
    ParseSummary summary;
    std::size_t pos = 0;
    while (pos < text.size()) {
        std::size_t end = text.find('\n', pos);
        if (end == std::string_view::npos) {
            end = text.size();
        }
        const std::string_view line = text.substr(pos, end - pos);
        pos = end + 1;
        ++summary.lines;
        ParsedLine parsed = parse_line(line, summary.lines);
        if (!parsed) {
            ++summary.error_count;
            if (summary.errors.size() < ParseSummary::kMaxStoredErrors) {
                summary.errors.push_back(parsed.error());
            }
        } else if (const auto &event = parsed.value(); event.has_value()) {
            ++summary.events;
            sink(*event);
        } else {
            ++summary.skipped;
        }
    }
    return summary;
}

// Read everything from a stream into a string. Returns false if reading failed.
[[nodiscard]] bool read_all(std::istream &in, std::string &out);

} // namespace tl

#endif
