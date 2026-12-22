// Turning findings and statistics into text or JSON.
#ifndef TRACELITE_REPORT_HPP
#define TRACELITE_REPORT_HPP

#include <ostream>
#include <string>
#include <string_view>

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

} // namespace tl

#endif
