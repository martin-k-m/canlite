#include "tracelite/parse.hpp"

#include <array>
#include <charconv>
#include <cstdint>
#include <iterator>
#include <limits>
#include <string>
#include <variant>

namespace tl {

namespace {

constexpr bool is_space(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\r';
}

constexpr std::string_view trim(std::string_view s) noexcept {
    while (!s.empty() && is_space(s.front())) {
        s.remove_prefix(1);
    }
    while (!s.empty() && is_space(s.back())) {
        s.remove_suffix(1);
    }
    return s;
}

// Take the next whitespace-separated token off the front of `rest`.
std::string_view next_token(std::string_view &rest) noexcept {
    while (!rest.empty() && is_space(rest.front())) {
        rest.remove_prefix(1);
    }
    std::size_t n = 0;
    while (n < rest.size() && !is_space(rest[n])) {
        ++n;
    }
    const std::string_view token = rest.substr(0, n);
    rest.remove_prefix(n);
    return token;
}

// A whole token must be consumed: "12x" is not a number.
template <typename T> bool parse_number(std::string_view s, int base, T &out) noexcept {
    if (s.empty()) {
        return false;
    }
    const char *first = s.data();
    const char *last = s.data() + s.size();
    const auto [ptr, ec] = std::from_chars(first, last, out, base);
    return ec == std::errc{} && ptr == last;
}

// "12.345678" -> 12345678 microseconds. Up to 9 fractional digits are accepted; digits
// beyond the sixth are dropped (not rounded).
bool parse_seconds(std::string_view s, Timestamp &out) noexcept {
    const std::size_t dot = s.find('.');
    const std::string_view whole = s.substr(0, dot);
    std::int64_t seconds = 0;
    if (!parse_number(whole, 10, seconds) || seconds < 0 ||
        seconds > std::numeric_limits<std::int64_t>::max() / 1000000 - 1) {
        return false;
    }
    std::int64_t micros = 0;
    if (dot != std::string_view::npos) {
        std::string_view frac = s.substr(dot + 1);
        if (frac.empty() || frac.size() > 9) {
            return false;
        }
        for (const char c : frac) {
            if (c < '0' || c > '9') {
                return false;
            }
        }
        frac = frac.substr(0, 6);
        std::int64_t digits = 0;
        if (!parse_number(frac, 10, digits)) {
            return false;
        }
        for (std::size_t i = frac.size(); i < 6; ++i) {
            digits *= 10;
        }
        micros = digits;
    }
    out = Timestamp(seconds * 1000000 + micros);
    return true;
}

ParseError fail(std::size_t line, std::string message) {
    return ParseError{line, std::move(message)};
}

std::uint8_t hex_value(char c) noexcept {
    if (c >= '0' && c <= '9') {
        return static_cast<std::uint8_t>(c - '0');
    }
    if (c >= 'a' && c <= 'f') {
        return static_cast<std::uint8_t>(c - 'a' + 10);
    }
    return static_cast<std::uint8_t>(c - 'A' + 10);
}

constexpr bool is_hex(char c) noexcept {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

constexpr bool valid_fd_length(std::size_t n) noexcept {
    return n <= 8 || n == 12 || n == 16 || n == 20 || n == 24 || n == 32 || n == 48 || n == 64;
}

// ---- CAN ---------------------------------------------------------------------

// `rest` is "can0 123#DEADBEEF" (the part after the time stamp).
ParsedLine parse_can_body(Timestamp t, std::string_view rest, std::size_t line_no) {
    const std::string_view iface = next_token(rest);
    const std::string_view frame = next_token(rest);
    if (iface.empty() || frame.empty()) {
        return fail(line_no, "expected: (time) interface ID#DATA");
    }
    if (!trim(rest).empty()) {
        return fail(line_no, "unexpected text after the frame");
    }
    const std::size_t hash = frame.find('#');
    if (hash == std::string_view::npos) {
        return fail(line_no, "missing '#' between id and data");
    }
    const std::string_view id_text = frame.substr(0, hash);
    std::string_view payload = frame.substr(hash + 1);
    if (id_text.size() != 3 && id_text.size() != 8) {
        return fail(line_no, "id must be 3 hex digits (11 bit) or 8 hex digits (29 bit)");
    }
    std::uint32_t id = 0;
    if (!parse_number(id_text, 16, id)) {
        return fail(line_no, "id is not hexadecimal");
    }
    const bool extended = id_text.size() == 8;
    if (!extended && id > 0x7FFU) {
        return fail(line_no, "11-bit id above 0x7FF");
    }
    if (extended && (id & 0x80000000U) != 0U) {
        return fail(line_no, "id has bits above bit 31 of the 29-bit field set");
    }

    CanFrame f;
    f.t = t;
    f.iface = Name(iface);
    f.extended = extended;

    if (extended && (id & can_err::kFlag) != 0U) { // an error frame
        CanError e;
        e.t = t;
        e.iface = Name(iface);
        e.classes = id & ~can_err::kFlag;
        return std::optional<Event>(e);
    }
    if (id > 0x1FFFFFFFU) {
        return fail(line_no, "29-bit id above 0x1FFFFFFF");
    }
    f.id = id;

    if (!payload.empty() && payload.front() == '#') { // FD: two hash signs, one flag digit
        payload.remove_prefix(1);
        if (payload.empty() || !is_hex(payload.front())) {
            return fail(line_no, "FD frame needs a flag digit after '##'");
        }
        const std::uint8_t flags = hex_value(payload.front());
        if (flags > 3) {
            return fail(line_no, "FD flag digit may only use bits BRS (1) and ESI (2)");
        }
        payload.remove_prefix(1);
        f.fd = true;
        f.brs = (flags & 1U) != 0U;
        f.esi = (flags & 2U) != 0U;
    } else if (!payload.empty() && payload.front() == 'R') { // remote frame, optional length
        const std::string_view dlc = payload.substr(1);
        unsigned length = 0;
        if (!dlc.empty() && (!parse_number(dlc, 10, length) || length > 8)) {
            return fail(line_no, "remote frame length must be 0 to 8");
        }
        f.remote = true;
        f.len = static_cast<std::uint8_t>(length);
        return std::optional<Event>(f);
    }
    if (payload.size() % 2 != 0) {
        return fail(line_no, "data must be whole bytes (an even number of hex digits)");
    }
    const std::size_t bytes = payload.size() / 2;
    if (bytes > (f.fd ? 64U : 8U)) {
        return fail(line_no, f.fd ? "FD frame with more than 64 data bytes"
                                  : "classic frame with more than 8 data bytes");
    }
    if (f.fd && !valid_fd_length(bytes)) {
        return fail(line_no, "FD data length is not one of 0-8, 12, 16, 20, 24, 32, 48, 64");
    }
    for (std::size_t i = 0; i < bytes; ++i) {
        const char hi = payload[2 * i];
        const char lo = payload[2 * i + 1];
        if (!is_hex(hi) || !is_hex(lo)) {
            return fail(line_no, "data is not hexadecimal");
        }
        f.data[i] = static_cast<std::uint8_t>((hex_value(hi) << 4U) | hex_value(lo));
    }
    f.len = static_cast<std::uint8_t>(bytes);
    return std::optional<Event>(f);
}

ParsedLine parse_candump(std::string_view line, std::size_t line_no) {
    // line starts with '('
    const std::size_t close = line.find(')');
    if (close == std::string_view::npos) {
        return fail(line_no, "time stamp is missing its closing ')'");
    }
    Timestamp t{};
    if (!parse_seconds(line.substr(1, close - 1), t)) {
        return fail(line_no, "bad time stamp, expected seconds.microseconds");
    }
    return parse_can_body(t, line.substr(close + 1), line_no);
}

// "# (0.133454) can0 node 0 is now error-passive". Returns nullopt for any other comment.
ParsedLine parse_comment(std::string_view line, std::size_t line_no) {
    std::string_view rest = trim(line.substr(1));
    if (rest.empty() || rest.front() != '(') {
        return std::optional<Event>{};
    }
    const std::size_t close = rest.find(')');
    if (close == std::string_view::npos) {
        return std::optional<Event>{};
    }
    Timestamp t{};
    if (!parse_seconds(rest.substr(1, close - 1), t)) {
        return std::optional<Event>{};
    }
    rest.remove_prefix(close + 1);
    const std::string_view iface = next_token(rest);
    if (next_token(rest) != "node") {
        return std::optional<Event>{};
    }
    int node = 0;
    if (!parse_number(next_token(rest), 10, node)) {
        return std::optional<Event>{};
    }
    if (next_token(rest) != "is" || next_token(rest) != "now") {
        return std::optional<Event>{};
    }
    const std::string_view state = next_token(rest);
    NodeStateNote note;
    note.t = t;
    note.iface = Name(iface);
    note.node = node;
    if (state == "error-active") {
        note.state = NodeState::ErrorActive;
    } else if (state == "error-passive") {
        note.state = NodeState::ErrorPassive;
    } else if (state == "bus-off") {
        note.state = NodeState::BusOff;
    } else {
        return fail(line_no, "unknown node state '" + std::string(state) + "'");
    }
    return std::optional<Event>(note);
}

// ---- I2C ---------------------------------------------------------------------

ParsedLine parse_i2c(std::string_view line, std::size_t line_no) {
    std::string_view rest = line;
    I2cEvent e;
    if (!parse_seconds(next_token(rest), e.t)) {
        return fail(line_no, "bad time stamp, expected seconds.microseconds");
    }
    const std::string_view bus = next_token(rest);
    const std::string_view kind = next_token(rest);
    if (bus.empty() || kind.empty()) {
        return fail(line_no, "expected: time bus EVENT");
    }
    e.bus = Name(bus);
    if (kind == "START") {
        e.kind = I2cKind::Start;
    } else if (kind == "RSTART") {
        e.kind = I2cKind::RepeatedStart;
    } else if (kind == "STOP") {
        e.kind = I2cKind::Stop;
    } else if (kind == "ADDR" || kind == "DATA") {
        e.kind = (kind == "ADDR") ? I2cKind::Address : I2cKind::Data;
        const std::string_view value = next_token(rest);
        unsigned v = 0;
        if (value.size() != 2 || !parse_number(value, 16, v)) {
            return fail(line_no, "value must be two hex digits");
        }
        if (e.kind == I2cKind::Address) {
            if (v > 0x7FU) {
                return fail(line_no, "7-bit address above 0x7F");
            }
            const std::string_view rw = next_token(rest);
            if (rw != "R" && rw != "W") {
                return fail(line_no, "expected R or W after the address");
            }
            e.read = (rw == "R");
        }
        e.value = static_cast<std::uint8_t>(v);
        const std::string_view ack = next_token(rest);
        if (ack != "ACK" && ack != "NACK") {
            return fail(line_no, "expected ACK or NACK");
        }
        e.ack = (ack == "ACK");
    } else {
        return fail(line_no, "unknown I2C event '" + std::string(kind) + "'");
    }
    if (!trim(rest).empty()) {
        return fail(line_no, "unexpected text at the end of the line");
    }
    return std::optional<Event>(e);
}

} // namespace

ParsedLine parse_line(std::string_view line, std::size_t line_number) {
    line = trim(line);
    if (line.empty()) {
        return std::optional<Event>{};
    }
    if (line.front() == '#') {
        return parse_comment(line, line_number);
    }
    if (line.front() == '(') {
        return parse_candump(line, line_number);
    }
    if (line.front() >= '0' && line.front() <= '9') {
        return parse_i2c(line, line_number);
    }
    return fail(line_number, "line is not a candump line, an I2C trace line or a comment");
}

bool read_all(std::istream &in, std::string &out) {
    out.clear();
    std::array<char, 65536> chunk{};
    // A short read at the end of the stream still delivers its bytes (gcount), so keep
    // going until a read delivers none.
    while (in.read(chunk.data(), static_cast<std::streamsize>(chunk.size())) || in.gcount() > 0) {
        out.append(chunk.data(), static_cast<std::size_t>(in.gcount()));
    }
    return !in.bad();
}

} // namespace tl
