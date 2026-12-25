#include "tracelite/cli.hpp"

#include <charconv>
#include <fstream>
#include <optional>
#include <string>
#include <vector>

#include "tracelite/checker.hpp"
#include "tracelite/dbc.hpp"
#include "tracelite/decode.hpp"
#include "tracelite/parse.hpp"
#include "tracelite/report.hpp"

namespace tl {

namespace {

ParseError bad(std::string message) {
    return ParseError{0, std::move(message)};
}

template <typename T> bool to_number(std::string_view s, int base, T &out) {
    if (s.empty()) {
        return false;
    }
    const auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), out, base);
    return ec == std::errc{} && ptr == s.data() + s.size();
}

std::vector<std::string_view> split(std::string_view s, char sep) {
    std::vector<std::string_view> parts;
    std::size_t pos = 0;
    while (true) {
        const std::size_t next = s.find(sep, pos);
        if (next == std::string_view::npos) {
            parts.push_back(s.substr(pos));
            return parts;
        }
        parts.push_back(s.substr(pos, next - pos));
        pos = next + 1;
    }
}

constexpr std::string_view kUsage =
    R"(tracelite: check CAN and I2C trace logs, and decode CAN signals with a DBC file

usage:
  tracelite check [options] FILE...    report problems found in the logs
  tracelite decode --dbc DBC FILE...   print signal values; report any outside [min|max]
  tracelite stats FILE...              counts and timing per CAN id and I2C address
  tracelite dump FILE...               print every event in a typed, readable form
  tracelite --version | --help

FILE is a path, or - for standard input. The formats are detected per line:
candump -L lines, canlite's "# ... node N is now ..." comments, and I2C trace lines.

check options:
  --rate ID:COUNT/WINDOW    at most COUNT frames of ID in any WINDOW   e.g. 0x100:10/50ms
  --period ID:PERIOD[:TOL]  ID should arrive every PERIOD, TOL percent  e.g. 0x100:10ms:20
                            (TOL defaults to 20). Both may repeat.
  --storm COUNT/WINDOW      error storm: COUNT error frames in WINDOW (default 10/5ms)
  --i2c-max-khz N           report I2C bytes faster than N kHz (default 400)
  --fail-on LEVEL           exit 1 at this level or worse: info, warning, error (default),
                            critical
  --format text|json        output format (default text)

decode options:
  --dbc FILE                the DBC file that describes the signals (required)
  --fail-on LEVEL, --format text|json    as for check; a value outside [min|max] is an error

exit codes: 0 fine, 1 findings at or above --fail-on (or lines not understood), 2 usage error
or unreadable file or DBC file.
)";

enum class Command : std::uint8_t { Check, Decode, Stats, Dump };

struct Options {
    Command command{Command::Check};
    std::vector<std::string> files;
    std::string dbc; // decode only
    Config config;
    Severity fail_on{Severity::Error};
    bool json{false};
};

// Either options or a one-line complaint.
struct ArgResult {
    std::optional<Options> options;
    std::string error;
    bool print_help{false};
    bool print_version{false};
};

ArgResult parse_args(std::span<const std::string_view> args) {
    ArgResult result;
    if (args.empty()) {
        result.error = "no command given";
        return result;
    }
    const std::string_view first = args[0];
    if (first == "--help" || first == "-h" || first == "help") {
        result.print_help = true;
        return result;
    }
    if (first == "--version") {
        result.print_version = true;
        return result;
    }
    Options opt;
    if (first == "check") {
        opt.command = Command::Check;
    } else if (first == "decode") {
        opt.command = Command::Decode;
    } else if (first == "stats") {
        opt.command = Command::Stats;
    } else if (first == "dump") {
        opt.command = Command::Dump;
    } else {
        result.error = "unknown command '" + std::string(first) + "'";
        return result;
    }
    for (std::size_t i = 1; i < args.size(); ++i) {
        const std::string_view a = args[i];
        const auto value = [&]() -> std::optional<std::string_view> {
            if (i + 1 >= args.size()) {
                return std::nullopt;
            }
            return args[++i];
        };
        const bool check_only =
            a == "--rate" || a == "--period" || a == "--storm" || a == "--i2c-max-khz";
        const bool report_option = a == "--fail-on" || a == "--format";
        if (check_only || report_option || a == "--dbc") {
            if (check_only && opt.command != Command::Check) {
                result.error = std::string(a) + " is only for the check command";
                return result;
            }
            if (report_option && opt.command != Command::Check && opt.command != Command::Decode) {
                result.error = std::string(a) + " is only for the check and decode commands";
                return result;
            }
            if (a == "--dbc" && opt.command != Command::Decode) {
                result.error = "--dbc is only for the decode command";
                return result;
            }
            const auto v = value();
            if (!v) {
                result.error = std::string(a) + " needs a value";
                return result;
            }
            if (a == "--dbc") {
                if (!opt.dbc.empty() || v->empty()) {
                    result.error = "--dbc needs one file name, once";
                    return result;
                }
                opt.dbc = std::string(*v);
            } else if (a == "--rate") {
                auto r = parse_rate_spec(*v);
                if (!r) {
                    result.error = "--rate: " + r.error().message;
                    return result;
                }
                opt.config.rates.push_back(r.value());
            } else if (a == "--period") {
                auto r = parse_period_spec(*v);
                if (!r) {
                    result.error = "--period: " + r.error().message;
                    return result;
                }
                opt.config.periods.push_back(r.value());
            } else if (a == "--storm") {
                const auto parts = split(*v, '/');
                std::uint32_t count = 0;
                if (parts.size() != 2 || !to_number(parts[0], 10, count)) {
                    result.error = "--storm: expected COUNT/WINDOW, for example 10/5ms";
                    return result;
                }
                const auto window = parse_duration(parts[1]);
                if (!window) {
                    result.error = "--storm: " + window.error().message;
                    return result;
                }
                opt.config.storm_count = count;
                opt.config.storm_window = window.value();
            } else if (a == "--i2c-max-khz") {
                double khz = 0.0;
                const auto [ptr, ec] = std::from_chars(v->data(), v->data() + v->size(), khz);
                if (ec != std::errc{} || ptr != v->data() + v->size()) {
                    result.error = "--i2c-max-khz: expected a number";
                    return result;
                }
                opt.config.i2c_max_khz = khz;
            } else if (a == "--fail-on") {
                if (*v == "info") {
                    opt.fail_on = Severity::Info;
                } else if (*v == "warning") {
                    opt.fail_on = Severity::Warning;
                } else if (*v == "error") {
                    opt.fail_on = Severity::Error;
                } else if (*v == "critical") {
                    opt.fail_on = Severity::Critical;
                } else {
                    result.error = "--fail-on: expected info, warning, error or critical";
                    return result;
                }
            } else { // --format
                if (*v == "json") {
                    opt.json = true;
                } else if (*v == "text") {
                    opt.json = false;
                } else {
                    result.error = "--format: expected text or json";
                    return result;
                }
            }
        } else if (a == "-" || a.empty() || a.front() != '-') {
            opt.files.emplace_back(a);
        } else {
            result.error = "unknown option '" + std::string(a) + "'";
            return result;
        }
    }
    if (opt.files.empty()) {
        result.error = "no file given";
        return result;
    }
    if (opt.command == Command::Decode && opt.dbc.empty()) {
        result.error = "decode needs --dbc FILE";
        return result;
    }
    if (const std::string problem = opt.config.validate(); !problem.empty()) {
        result.error = problem;
        return result;
    }
    result.options = std::move(opt);
    return result;
}

// Reads a whole input into `text`. The file is closed when `file` goes out of scope (RAII).
bool read_input(const std::string &path, std::istream &stdin_stream, std::string &text,
                std::ostream &err) {
    if (path == "-") {
        return read_all(stdin_stream, text);
    }
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        err << "tracelite: cannot open " << path << "\n";
        return false;
    }
    if (!read_all(file, text)) {
        err << "tracelite: error while reading " << path << "\n";
        return false;
    }
    return true;
}

int run_decode(const Options &opt, const Dbc &dbc, const std::string &path, const std::string &text,
               std::ostream &out) {
    SignalDecoder decoder(dbc);
    FindingSink findings;
    DecodeWriter writer(out, opt.json);
    writer.begin(path);
    const ParseSummary parse = parse_text(text, [&](const Event &event) {
        if (const auto *frame = std::get_if<CanFrame>(&event)) {
            for (const Reading &reading : decoder.decode(*frame, findings)) {
                writer.value(*frame, reading);
            }
        }
    });
    decoder.finish(findings);
    findings.sort_by_time();
    writer.end(parse, findings, decoder);
    const bool parse_fails = parse.error_count > 0 && opt.fail_on <= Severity::Error;
    return (findings.count_at_least(opt.fail_on) > 0 || parse_fails) ? kExitFindings : kExitOk;
}

int run_one(const Options &opt, const std::string &path, const std::string &text,
            std::ostream &out) {
    if (opt.command == Command::Dump) {
        const ParseSummary parse =
            parse_text(text, [&](const Event &e) { out << describe(e) << "\n"; });
        for (const ParseError &e : parse.errors) {
            out << std::format("line {}: not understood: {}\n", e.line, e.message);
        }
        if (parse.error_count > parse.errors.size()) {
            out << std::format("... and {} more lines not understood\n",
                               parse.error_count - parse.errors.size());
        }
        return parse.error_count > 0 ? kExitFindings : kExitOk;
    }
    DefaultChecker checker(opt.config);
    const ParseSummary parse = parse_text(text, [&](const Event &e) { checker.feed(e); });
    checker.finish();
    const FindingSink &findings = checker.findings();
    const auto &stats = checker.rule<StatsRule>();
    if (opt.command == Command::Stats) {
        write_stats_text(out, path, parse, stats);
        return parse.error_count > 0 ? kExitFindings : kExitOk;
    }
    if (opt.json) {
        write_check_json(out, path, parse, findings, stats);
    } else {
        write_check_text(out, path, parse, findings, stats);
    }
    const bool parse_fails = parse.error_count > 0 && opt.fail_on <= Severity::Error;
    return (findings.count_at_least(opt.fail_on) > 0 || parse_fails) ? kExitFindings : kExitOk;
}

} // namespace

Result<std::uint32_t> parse_id_text(std::string_view text) {
    if (text.starts_with("0x") || text.starts_with("0X")) {
        text.remove_prefix(2);
    }
    std::uint32_t id = 0;
    if (!to_number(text, 16, id) || id > 0x1FFFFFFFU) {
        return bad("'" + std::string(text) + "' is not a CAN id (hex, up to 0x1FFFFFFF)");
    }
    return id;
}

Result<Timestamp> parse_duration(std::string_view text) {
    std::int64_t scale = 1000; // milliseconds by default
    if (text.ends_with("ms")) {
        text.remove_suffix(2);
    } else if (text.ends_with("us")) {
        text.remove_suffix(2);
        scale = 1;
    }
    std::int64_t n = 0;
    if (!to_number(text, 10, n) || n <= 0 || n > 3'600'000) {
        return bad("duration must be a positive whole number with an optional ms or us suffix");
    }
    return Timestamp(n * scale);
}

Result<RateLimit> parse_rate_spec(std::string_view text) {
    const auto colon = split(text, ':');
    if (colon.size() != 2) {
        return bad("expected ID:COUNT/WINDOW, for example 0x100:10/50ms");
    }
    const auto id = parse_id_text(colon[0]);
    if (!id) {
        return id.error();
    }
    const auto slash = split(colon[1], '/');
    std::uint32_t count = 0;
    if (slash.size() != 2 || !to_number(slash[0], 10, count) || count == 0 ||
        count > RateLimit::kMaxCount) {
        return bad("COUNT must be a whole number from 1 to " +
                   std::to_string(RateLimit::kMaxCount));
    }
    const auto window = parse_duration(slash[1]);
    if (!window) {
        return window.error();
    }
    return RateLimit{id.value(), count, window.value()};
}

Result<PeriodSpec> parse_period_spec(std::string_view text) {
    const auto parts = split(text, ':');
    if (parts.size() < 2 || parts.size() > 3) {
        return bad("expected ID:PERIOD[:TOLERANCE], for example 0x100:10ms:20");
    }
    const auto id = parse_id_text(parts[0]);
    if (!id) {
        return id.error();
    }
    const auto period = parse_duration(parts[1]);
    if (!period) {
        return period.error();
    }
    std::uint32_t tolerance = 20;
    if (parts.size() == 3 && (!to_number(parts[2], 10, tolerance) || tolerance > 100)) {
        return bad("TOLERANCE must be a whole percent from 0 to 100");
    }
    return PeriodSpec{id.value(), period.value(), tolerance};
}

int run_cli(std::span<const std::string_view> args, std::istream &in, std::ostream &out,
            std::ostream &err) {
    const ArgResult parsed = parse_args(args);
    if (parsed.print_help) {
        out << kUsage;
        return kExitOk;
    }
    if (parsed.print_version) {
        out << "tracelite " << kVersion << "\n";
        return kExitOk;
    }
    if (!parsed.options) {
        err << "tracelite: " << parsed.error << "\n\n" << kUsage;
        return kExitUsage;
    }
    const Options &opt = *parsed.options;
    Dbc dbc;
    if (opt.command == Command::Decode) {
        std::string dbc_text;
        if (!read_input(opt.dbc, in, dbc_text, err)) {
            return kExitUsage;
        }
        Result<Dbc> loaded = parse_dbc(dbc_text);
        if (!loaded) {
            const ParseError &e = loaded.error();
            err << "tracelite: " << opt.dbc << ": ";
            if (e.line > 0) {
                err << "line " << e.line << ": ";
            }
            err << e.message << "\n";
            return kExitUsage;
        }
        dbc = std::move(loaded).value();
    }
    int exit_code = kExitOk;
    bool first = true;
    for (const std::string &path : opt.files) {
        std::string text;
        if (!read_input(path, in, text, err)) {
            return kExitUsage;
        }
        if (!first) {
            out << "\n";
        }
        first = false;
        const int code = opt.command == Command::Decode ? run_decode(opt, dbc, path, text, out)
                                                        : run_one(opt, path, text, out);
        exit_code = std::max(exit_code, code);
    }
    return exit_code;
}

} // namespace tl
