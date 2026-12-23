// Turning findings and statistics into text or JSON.
#ifndef TRACELITE_REPORT_HPP
#define TRACELITE_REPORT_HPP

#include <ostream>
#include <string>
#include <string_view>

#include "tracelite/decode.hpp"
#include "tracelite/events.hpp"
#include "tracelite/finding.hpp"
#include "tracelite/parse.hpp"
#include "tracelite/stats.hpp"

namespace tl {

// "12.345678" for a time stamp in microseconds.
[[nodiscard]] std::string format_time(Timestamp t);

// One line per event, for the `dump` command.
[[nodiscard]] std::string describe(const Event &event);

// Escape a string for a JSON string literal (without the quotes).
[[nodiscard]] std::string json_escape(std::string_view text);

void write_check_text(std::ostream &out, std::string_view source, const ParseSummary &parse,
                      const FindingSink &findings, const StatsRule &stats);
void write_check_json(std::ostream &out, std::string_view source, const ParseSummary &parse,
                      const FindingSink &findings, const StatsRule &stats);
void write_stats_text(std::ostream &out, std::string_view source, const ParseSummary &parse,
                      const StatsRule &stats);

// Output of the `decode` command. Values are written one at a time, as the log is read, so
// call begin(), then value() for every reading, then end().
class DecodeWriter {
  public:
    DecodeWriter(std::ostream &out, bool json) : out_(&out), json_(json) {
    }
    void begin(std::string_view source);
    void value(const CanFrame &frame, const Reading &reading);
    void end(const ParseSummary &parse, const FindingSink &findings, const SignalDecoder &decoder);

  private:
    std::ostream *out_; // not owned
    bool json_;
    bool first_value_{true};
};

} // namespace tl

#endif
