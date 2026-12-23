// The command line, as a function: easy to test without starting a process.
#ifndef TRACELITE_CLI_HPP
#define TRACELITE_CLI_HPP

#include <istream>
#include <ostream>
#include <span>
#include <string_view>

#include "tracelite/result.hpp"
#include "tracelite/rules.hpp"

namespace tl {

inline constexpr std::string_view kVersion = "0.1.0";

// Exit codes of run_cli.
inline constexpr int kExitOk = 0;       // no finding at or above the --fail-on level
inline constexpr int kExitFindings = 1; // there is a finding at or above the level (or a line
                                        // that could not be parsed)
inline constexpr int kExitUsage = 2;    // bad arguments, a file that cannot be read, or a bad DBC

// args does not include the program name. `in` is used for the file name "-".
int run_cli(std::span<const std::string_view> args, std::istream &in, std::ostream &out,
            std::ostream &err);

// Pieces of the argument parsing, exposed for tests. Errors come back as a ParseError whose
// message says what is wrong (line is 0).
[[nodiscard]] Result<std::uint32_t> parse_id_text(std::string_view text);
[[nodiscard]] Result<Timestamp> parse_duration(std::string_view text);     // "50", "50ms", "250us"
[[nodiscard]] Result<RateLimit> parse_rate_spec(std::string_view text);    // "0x100:10/50ms"
[[nodiscard]] Result<PeriodSpec> parse_period_spec(std::string_view text); // "0x100:10ms:20"

} // namespace tl

#endif
