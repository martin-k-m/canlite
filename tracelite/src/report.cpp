#include "tracelite/report.hpp"

#include <array>
#include <cmath>
#include <format>
#include <string>

#include "tracelite/dbc.hpp"

namespace tl {

namespace {

constexpr std::array<Severity, 4> kSeveritiesDescending = {Severity::Critical, Severity::Error,
                                                           Severity::Warning, Severity::Info};

std::string hex_bytes(const CanFrame &f) {
    std::string out;
    for (std::size_t i = 0; i < f.len; ++i) {
        out += std::format("{:02X}", f.data[i]);
    }
    return out;
}

std::string counts_text(const FindingSink &findings) {
    return std::format("{} critical, {} error, {} warning, {} info",
                       findings.count(Severity::Critical), findings.count(Severity::Error),
                       findings.count(Severity::Warning), findings.count(Severity::Info));
}

std::string summary_line(const ParseSummary &parse, const FindingSink &findings,
                         const StatsRule &stats) {
    return std::format(
        "{} lines, {} events ({} CAN frames, {} error frames, {} node state notes, {} I2C events), "
        "{} lines not understood; findings: {}",
        parse.lines, parse.events, stats.can_frames(), stats.error_frames(), stats.state_notes(),
        stats.i2c_events(), parse.error_count, counts_text(findings));
}

void write_parse_errors_text(std::ostream &out, const ParseSummary &parse) {
    for (const ParseError &e : parse.errors) {
        out << std::format("  line {}: not understood: {}\n", e.line, e.message);
    }
    if (parse.error_count > parse.errors.size()) {
        out << std::format("  ... and {} more lines not understood\n",
                           parse.error_count - parse.errors.size());
    }
}

void write_findings_text(std::ostream &out, const FindingSink &findings) {
    for (const Finding &f : findings.all()) {
        out << std::format("  [{}] {} {}: {}\n", to_string(f.severity), format_time(f.t), f.rule,
                           f.message);
    }
}

// The "counts", "parse_errors" and "findings" members, and the closing brace.
void write_findings_json(std::ostream &out, const ParseSummary &parse,
                         const FindingSink &findings) {
    out << "  \"counts\": {";
    bool first = true;
    for (const Severity s : kSeveritiesDescending) {
        out << (first ? "" : ", ") << "\"" << to_string(s) << "\": " << findings.count(s);
        first = false;
    }
    out << "},\n  \"parse_errors\": [";
    first = true;
    for (const ParseError &e : parse.errors) {
        out << (first ? "" : ", ")
            << std::format(R"({{"line": {}, "message": "{}"}})", e.line, json_escape(e.message));
        first = false;
    }
    out << "],\n  \"findings\": [";
    first = true;
    for (const Finding &f : findings.all()) {
        out << (first ? "\n    " : ",\n    ")
            << std::format("{{\"severity\": \"{}\", \"time\": \"{}\", \"rule\": \"{}\", "
                           "\"message\": \"{}\"}}",
                           to_string(f.severity), format_time(f.t), json_escape(f.rule),
                           json_escape(f.message));
        first = false;
    }
    out << (first ? "" : "\n  ") << "]\n}\n";
}

} // namespace

std::string format_time(Timestamp t) {
    const auto us = t.count();
    return std::format("{}.{:06}", us / 1000000, (us < 0 ? -us : us) % 1000000);
}

std::string describe(const Event &event) {
    return std::visit(
        [](const auto &e) -> std::string {
            using T = std::decay_t<decltype(e)>;
            if constexpr (std::is_same_v<T, CanFrame>) {
                std::string kind = e.fd ? "FD" : (e.remote ? "RTR" : "CAN");
                if (e.brs) {
                    kind += "+BRS";
                }
                if (e.esi) {
                    kind += "+ESI";
                }
                const std::string id =
                    e.extended ? std::format("0x{:08X}", e.id) : std::format("0x{:03X}", e.id);
                return std::format("{} {} {} id={} len={} data={}", format_time(e.t),
                                   e.iface.view(), kind, id, e.len,
                                   e.remote ? std::string("-") : hex_bytes(e));
            } else if constexpr (std::is_same_v<T, CanError>) {
                return std::format("{} {} ERROR classes=0x{:X}{}{}{}{}", format_time(e.t),
                                   e.iface.view(), e.classes, e.has(can_err::kAck) ? " ack" : "",
                                   e.has(can_err::kProtocol) ? " protocol" : "",
                                   e.has(can_err::kBusError) ? " bus-error" : "",
                                   e.has(can_err::kBusOff) ? " bus-off" : "");
            } else if constexpr (std::is_same_v<T, NodeStateNote>) {
                return std::format("{} {} STATE node={} {}", format_time(e.t), e.iface.view(),
                                   e.node, to_string(e.state));
            } else {
                switch (e.kind) {
                case I2cKind::Address:
                    return std::format("{} {} I2C ADDR 0x{:02X} {} {}", format_time(e.t),
                                       e.bus.view(), e.value, e.read ? "R" : "W",
                                       e.ack ? "ACK" : "NACK");
                case I2cKind::Data:
                    return std::format("{} {} I2C DATA 0x{:02X} {}", format_time(e.t), e.bus.view(),
                                       e.value, e.ack ? "ACK" : "NACK");
                default:
                    return std::format("{} {} I2C {}", format_time(e.t), e.bus.view(),
                                       to_string(e.kind));
                }
            }
        },
        event);
}

std::string json_escape(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (static_cast<unsigned char>(c) >= 0x80U) {
            // Logs and file names are bytes; JSON must be UTF-8.
            const std::size_t n = utf8_length(text.substr(i));
            if (n == 0) {
                out += "\xEF\xBF\xBD"; // U+FFFD, the replacement character
            } else {
                out += text.substr(i, n);
                i += n - 1;
            }
            continue;
        }
        switch (c) {
        case '"':
            out += "\\\"";
            break;
        case '\\':
            out += "\\\\";
            break;
        case '\n':
            out += "\\n";
            break;
        case '\r':
            out += "\\r";
            break;
        case '\t':
            out += "\\t";
            break;
        default:
            if (static_cast<unsigned char>(c) < 0x20U) {
                out +=
                    std::format("\\u{:04x}", static_cast<unsigned>(static_cast<unsigned char>(c)));
            } else {
                out += c;
            }
        }
    }
    return out;
}

void write_check_text(std::ostream &out, std::string_view source, const ParseSummary &parse,
                      const FindingSink &findings, const StatsRule &stats) {
    out << "tracelite check " << source << "\n";
    write_parse_errors_text(out, parse);
    write_findings_text(out, findings);
    if (findings.all().empty() && parse.error_count == 0) {
        out << "  no findings\n";
    }
    out << "summary: " << summary_line(parse, findings, stats) << "\n";
}

void write_check_json(std::ostream &out, std::string_view source, const ParseSummary &parse,
                      const FindingSink &findings, const StatsRule &stats) {
    out << "{\n  \"source\": \"" << json_escape(source) << "\",\n";
    out << std::format("  \"lines\": {}, \"events\": {}, \"can_frames\": {}, \"error_frames\": {}, "
                       "\"i2c_events\": {}, \"lines_not_understood\": {},\n",
                       parse.lines, parse.events, stats.can_frames(), stats.error_frames(),
                       stats.i2c_events(), parse.error_count);
    write_findings_json(out, parse, findings);
}

void write_stats_text(std::ostream &out, std::string_view source, const ParseSummary &parse,
                      const StatsRule &stats) {
    out << "tracelite stats " << source << "\n";
    out << std::format("  {} lines, {} events, {} lines not understood; time {} to {}\n",
                       parse.lines, parse.events, parse.error_count,
                       format_time(stats.first_time()), format_time(stats.last_time()));
    if (!stats.can_ids().empty()) {
        out << "  CAN ids:\n";
        out << "    iface  id          frames  len     mean gap     min gap      max gap      "
               "std dev\n";
        for (const auto &[key, s] : stats.can_ids()) {
            const std::string id =
                key.extended ? std::format("0x{:08X}", key.id) : std::format("0x{:03X}", key.id);
            const std::string len = s.min_len == s.max_len
                                        ? std::format("{}", s.max_len)
                                        : std::format("{}-{}", s.min_len, s.max_len);
            if (s.gap_us.count() == 0) {
                out << std::format("    {:<6} {:<11} {:>6}  {:<7} (single frame)\n",
                                   key.iface.view(), id, s.frames, len);
            } else {
                out << std::format("    {:<6} {:<11} {:>6}  {:<7} {:>9.1f} us {:>9.1f} us {:>9.1f} "
                                   "us {:>8.1f} us\n",
                                   key.iface.view(), id, s.frames, len, s.gap_us.mean(),
                                   s.gap_us.min(), s.gap_us.max(), s.gap_us.stddev());
            }
        }
    }
    if (stats.error_frames() > 0 || stats.state_notes() > 0) {
        out << std::format("  {} error frames, {} node state notes\n", stats.error_frames(),
                           stats.state_notes());
    }
    if (!stats.i2c_addresses().empty()) {
        out << "  I2C addresses:\n    addr  transactions  NACKed  bytes written  bytes read\n";
        for (const auto &[addr, s] : stats.i2c_addresses()) {
            out << std::format("    0x{:02X}  {:>12}  {:>6}  {:>13}  {:>10}\n", addr,
                               s.transactions, s.nacked, s.bytes_written, s.bytes_read);
        }
    }
}

void DecodeWriter::begin(std::string_view source) {
    if (json_) {
        *out_ << "{\n  \"source\": \"" << json_escape(source) << "\",\n  \"values\": [";
    } else {
        *out_ << "tracelite decode " << source << "\n";
    }
}

void DecodeWriter::value(const CanFrame &frame, const Reading &r) {
    const Signal &s = *r.signal;
    if (!json_) {
        *out_ << std::format("  {} {} {}.{} = {:.15g}{}{}", format_time(frame.t),
                             frame.iface.view(), r.message->name, s.name, r.value,
                             s.unit.empty() ? "" : " ", s.unit);
        if (r.outside) {
            *out_ << std::format("  <-- outside [{:.15g}|{:.15g}]", s.minimum, s.maximum);
        }
        *out_ << "\n";
        return;
    }
    const std::string raw = s.is_signed ? std::format("{}", static_cast<std::int64_t>(r.raw))
                                        : std::format("{}", r.raw);
    // JSON has no infinity: a value too large for a double is written as null
    const std::string value = std::isfinite(r.value) ? std::format("{}", r.value) : "null";
    *out_ << (first_value_ ? "\n    " : ",\n    ")
          << std::format("{{\"time\": \"{}\", \"iface\": \"{}\", \"id\": {}, \"extended\": {}, "
                         "\"message\": \"{}\", \"signal\": \"{}\", \"raw\": {}, \"value\": {}, "
                         "\"unit\": \"{}\", \"outside_range\": {}}}",
                         format_time(frame.t), json_escape(frame.iface.view()), r.message->id,
                         r.message->extended, r.message->name, s.name, raw, value,
                         json_escape(s.unit), r.outside);
    first_value_ = false;
}

void DecodeWriter::end(const ParseSummary &parse, const FindingSink &findings,
                       const SignalDecoder &decoder) {
    if (json_) {
        *out_ << (first_value_ ? "" : "\n  ") << "],\n";
        *out_ << std::format("  \"lines\": {}, \"frames_decoded\": {}, \"frames_unknown_id\": {}, "
                             "\"values_outside_range\": {}, \"lines_not_understood\": {},\n",
                             parse.lines, decoder.frames_decoded(), decoder.frames_unknown(),
                             decoder.values_outside(), parse.error_count);
        write_findings_json(*out_, parse, findings);
        return;
    }
    write_parse_errors_text(*out_, parse);
    write_findings_text(*out_, findings);
    *out_ << std::format("summary: {} lines, {} frames decoded, {} with an id not in the DBC, "
                         "{} values ({} outside their range), {} lines not understood; "
                         "findings: {}\n",
                         parse.lines, decoder.frames_decoded(), decoder.frames_unknown(),
                         decoder.values(), decoder.values_outside(), parse.error_count,
                         counts_text(findings));
}

} // namespace tl
