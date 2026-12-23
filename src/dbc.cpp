#include "tracelite/dbc.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <format>

#include "tracelite/decode.hpp"

namespace tl {

namespace {

// Words that start a section of a DBC file. Any of them ends a BO_ block.
constexpr auto kKeywords = std::to_array<std::string_view>(
    {"VERSION",     "NS_",          "NS_DESC_",        "BS_",
     "BU_",         "BO_",          "BO_TX_BU_",       "CM_",
     "BA_DEF_",     "BA_",          "BA_DEF_DEF_",     "BA_DEF_REL_",
     "BA_REL_",     "BA_SGTYPE_",   "BA_DEF_DEF_REL_", "BA_DEF_SGTYPE_",
     "BU_SG_REL_",  "BU_EV_REL_",   "BU_BO_REL_",      "VAL_",
     "VAL_TABLE_",  "SIG_GROUP_",   "SIG_TYPE_REF_",   "SGTYPE_",
     "SGTYPE_VAL_", "SIG_VALTYPE_", "SG_MUL_VAL_",     "SIGTYPE_VALTYPE_",
     "EV_",         "EV_DATA_",     "ENVVAR_DATA_",    "CAT_",
     "CAT_DEF_",    "FILTER"});

struct Statement {
    std::string_view text;
    std::size_t line{0}; // the line it starts on
    bool unterminated{false};
};

// One statement is one line, except that a quoted string may run over several lines (CM_
// comments do). "//" outside a string starts a comment that runs to the end of the line.
Statement take_statement(std::string_view text, std::size_t &pos, std::size_t &line) {
    Statement st;
    st.line = line;
    const std::size_t begin = pos;
    std::size_t comment = std::string_view::npos;
    bool quoted = false;
    for (; pos < text.size(); ++pos) {
        const char c = text[pos];
        const char next = pos + 1 < text.size() ? text[pos + 1] : '\0';
        if (c == '\n') {
            ++line;
            if (!quoted) {
                break;
            }
        } else if (comment != std::string_view::npos) {
            continue;
        } else if (quoted && c == '\\' && next == '"') {
            ++pos; // an escaped quote does not close the string
        } else if (c == '"') {
            quoted = !quoted;
        } else if (!quoted && c == '/' && next == '/') {
            comment = pos;
        }
    }
    st.text = text.substr(begin, std::min(pos, comment) - begin);
    st.unterminated = quoted;
    ++pos; // step over the newline
    return st;
}

constexpr bool is_word(char c) noexcept {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

// Reads one statement from left to right. Each function skips spaces first, then takes what it
// was asked for, or says no.
class Cursor {
  public:
    explicit Cursor(std::string_view text) : rest_(text) {
    }

    [[nodiscard]] bool done() {
        while (!rest_.empty() && (rest_.front() == ' ' || rest_.front() == '\t' ||
                                  rest_.front() == '\r' || rest_.front() == '\n')) {
            rest_.remove_prefix(1);
        }
        return rest_.empty();
    }

    // Letters, digits and underscores. Empty if the next character is something else.
    std::string_view word() {
        std::size_t n = 0;
        if (!done()) {
            while (n < rest_.size() && is_word(rest_[n])) {
                ++n;
            }
        }
        const std::string_view w = rest_.substr(0, n);
        rest_.remove_prefix(n);
        return w;
    }

    [[nodiscard]] bool take(char c) {
        if (done() || rest_.front() != c) {
            return false;
        }
        rest_.remove_prefix(1);
        return true;
    }

    // An integer or a floating point number, by the type asked for. "12x" is not a number.
    template <typename T> [[nodiscard]] bool number(T &out) {
        if (done()) {
            return false;
        }
        std::string_view s = rest_;
        if (s.starts_with('+') && !s.starts_with("+-")) {
            s.remove_prefix(1);
        }
        const auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), out);
        if (ec != std::errc{}) {
            return false;
        }
        rest_.remove_prefix(static_cast<std::size_t>(ptr - rest_.data()));
        return rest_.empty() || !is_word(rest_.front());
    }

    // "text", where \" stands for a quote.
    [[nodiscard]] bool quoted(std::string &out) {
        if (!take('"')) {
            return false;
        }
        while (!rest_.empty() && rest_.front() != '"') {
            if (rest_.starts_with("\\\"")) {
                rest_.remove_prefix(1);
            }
            out += rest_.front();
            rest_.remove_prefix(1);
        }
        return take('"');
    }

  private:
    std::string_view rest_;
};

// The length of the UTF-8 sequence that `s` starts with, or 0 if it does not start with one.
std::size_t utf8_length(std::string_view s) noexcept {
    const auto byte = [&](std::size_t i) { return static_cast<unsigned char>(s[i]); };
    const unsigned char b = byte(0);
    std::size_t n = 0;
    if (b < 0x80) {
        n = 1;
    } else if (b >= 0xC2 && b <= 0xDF) {
        n = 2;
    } else if (b >= 0xE0 && b <= 0xEF) {
        n = 3;
    } else if (b >= 0xF0 && b <= 0xF4) {
        n = 4;
    }
    if (n == 0 || n > s.size()) {
        return 0;
    }
    for (std::size_t i = 1; i < n; ++i) {
        if ((byte(i) & 0xC0U) != 0x80U) {
            return 0;
        }
    }
    // overlong forms, surrogates and values above U+10FFFF are not UTF-8 either
    if ((b == 0xE0 && byte(1) < 0xA0) || (b == 0xED && byte(1) >= 0xA0) ||
        (b == 0xF0 && byte(1) < 0x90) || (b == 0xF4 && byte(1) >= 0x90)) {
        return 0;
    }
    return n;
}

// Units get printed, so make them safe to print: valid UTF-8 and no control characters. DBC
// files are often Latin-1, where the degree sign is the single byte 0xB0; convert such bytes.
std::string printable(std::string_view raw) {
    std::string out;
    for (std::size_t i = 0; i < raw.size();) {
        const auto b = static_cast<unsigned char>(raw[i]);
        const std::size_t n = utf8_length(raw.substr(i));
        const bool control = b < 0x20 || b == 0x7F || (n == 0 && b < 0xA0) ||
                             (n == 2 && b == 0xC2 && static_cast<unsigned char>(raw[i + 1]) < 0xA0);
        if (control) {
            out += '?';
        } else if (n == 0) {
            out += static_cast<char>(0xC0U | (static_cast<unsigned>(b) >> 6U));
            out += static_cast<char>(0x80U | (static_cast<unsigned>(b) & 0x3FU));
        } else {
            out += raw.substr(i, n);
        }
        i += n == 0 ? 1 : n;
    }
    return out;
}

// BO_ <id> <name>: <size> <sender>
// Returns what is wrong, or an empty string. `current` is where the next SG_ lines go.
std::string parse_message(Cursor &c, Dbc &dbc, Message *&current) {
    constexpr std::string_view kShape = "expected: BO_ id name: size sender";
    std::uint32_t written_id = 0;
    Message m;
    if (!c.number(written_id)) {
        return std::string(kShape);
    }
    m.name = c.word();
    if (m.name.empty() || !c.take(':') || !c.number(m.size)) {
        return std::string(kShape);
    }
    c.word(); // the sending node, which decoding does not need
    if (!c.done()) {
        return std::string(kShape);
    }
    current = nullptr;
    // Vector's tools park signals that belong to no message in a made-up one. Skip it.
    if (m.name == "VECTOR__INDEPENDENT_SIG_MSG") {
        return {};
    }
    m.extended = (written_id & 0x80000000U) != 0U;
    m.id = written_id & 0x7FFFFFFFU;
    if (m.extended && m.id > 0x1FFFFFFFU) {
        return std::format("message {}: the id does not fit in 29 bits", m.name);
    }
    if (!m.extended && m.id > 0x7FFU) {
        return std::format("message {}: the id does not fit in 11 bits (a 29-bit id is written "
                           "with bit 31 set)",
                           m.name);
    }
    if (m.size > Dbc::kMaxBytes) {
        return std::format("message {}: {} bytes is more than a CAN FD frame holds (64)", m.name,
                           m.size);
    }
    const auto [it, added] = dbc.messages.try_emplace({m.id, m.extended}, std::move(m));
    if (!added) {
        return std::format("message id {} appears twice", written_id);
    }
    current = &it->second;
    return {};
}

// SG_ <name> : <start>|<length>@<order><sign> (<factor>,<offset>) [<min>|<max>] "<unit>" <nodes>
std::string parse_signal(Cursor &c, Message &message) {
    Signal s;
    s.name = c.word();
    if (s.name.empty()) {
        return "SG_ needs a signal name";
    }
    const auto expected = [&](std::string_view what) {
        return std::format("signal {}: expected {}", s.name, what);
    };
    if (!c.take(':')) {
        const std::string_view marker = c.word();
        if (!marker.empty()) {
            return std::format("signal {} is multiplexed (marker '{}'): multiplexed messages are "
                               "not supported",
                               s.name, marker);
        }
        return expected("':' after the name");
    }
    if (!c.number(s.start) || !c.take('|') || !c.number(s.length) || !c.take('@')) {
        return expected("start|length@");
    }
    if (c.take('0')) {
        s.big_endian = true;
    } else if (!c.take('1')) {
        return expected("byte order 0 or 1 after '@'");
    }
    if (c.take('-')) {
        s.is_signed = true;
    } else if (!c.take('+')) {
        return expected("'+' or '-' after the byte order");
    }
    if (!c.take('(') || !c.number(s.factor) || !c.take(',') || !c.number(s.offset) ||
        !c.take(')')) {
        return expected("(factor,offset)");
    }
    if (!c.take('[') || !c.number(s.minimum) || !c.take('|') || !c.number(s.maximum) ||
        !c.take(']')) {
        return expected("[min|max]");
    }
    std::string unit;
    if (!c.quoted(unit)) {
        return expected("a unit in quotes");
    }
    s.unit = printable(unit);
    while (!c.done()) { // receiving nodes, separated by commas or spaces
        if (!c.take(',') && c.word().empty()) {
            return expected("only node names after the unit");
        }
    }

    if (s.length < 1 || s.length > 64) {
        return std::format("signal {}: the length must be 1 to 64 bits", s.name);
    }
    if (s.start >= 8 * Dbc::kMaxBytes || bytes_needed(s) > message.size) {
        return std::format("signal {} does not fit in the {} bytes of message {}", s.name,
                           message.size, message.name);
    }
    if (!std::isfinite(s.factor) || !std::isfinite(s.offset) || !std::isfinite(s.minimum) ||
        !std::isfinite(s.maximum)) {
        return std::format("signal {}: factor, offset, min and max must be finite numbers", s.name);
    }
    if (s.minimum > s.maximum) {
        return std::format("signal {}: the minimum is above the maximum", s.name);
    }
    if (std::ranges::any_of(message.signals,
                            [&](const Signal &other) { return other.name == s.name; })) {
        return std::format("signal {} appears twice in message {}", s.name, message.name);
    }
    if (message.signals.size() == Dbc::kMaxSignals) {
        return std::format("message {}: more than {} signals", message.name, Dbc::kMaxSignals);
    }
    message.signals.push_back(std::move(s));
    return {};
}

// SIG_VALTYPE_ <id> <signal> : <type>;   type 1 is float, 2 is double
std::string check_value_type(Cursor &c) {
    if (c.done()) {
        return {}; // the bare word in the NS_ list
    }
    std::uint32_t id = 0;
    std::uint32_t type = 0;
    const bool has_id = c.number(id);
    const std::string_view name = c.word();
    static_cast<void>(c.take(':')); // some files leave the colon out
    if (!has_id || name.empty() || !c.number(type)) {
        return "expected: SIG_VALTYPE_ id signal : type";
    }
    if (type != 0) {
        return std::format("signal {} is floating point (SIG_VALTYPE_): only integer signals are "
                           "supported",
                           name);
    }
    return {};
}

} // namespace

Result<Dbc> parse_dbc(std::string_view text) {
    if (text.starts_with("\xEF\xBB\xBF")) { // byte order mark
        text.remove_prefix(3);
    }
    Dbc dbc;
    bool in_block = false;      // after a BO_ line, until another section starts
    Message *current = nullptr; // null inside the block of unassigned signals
    std::size_t pos = 0;
    std::size_t line = 1;
    while (pos < text.size()) {
        const Statement st = take_statement(text, pos, line);
        if (st.unterminated) {
            return ParseError{st.line, "a quoted string is never closed"};
        }
        Cursor c(st.text);
        if (c.done()) {
            continue;
        }
        const std::string_view keyword = c.word();
        std::string problem;
        if (keyword == "SG_") {
            if (!in_block) {
                problem = "SG_ line outside a BO_ block";
            } else if (current != nullptr) {
                problem = parse_signal(c, *current);
            }
        } else if (keyword == "BO_") {
            in_block = true;
            problem = parse_message(c, dbc, current);
        } else if (std::ranges::find(kKeywords, keyword) != kKeywords.end()) {
            in_block = false;
            if (keyword == "SIG_VALTYPE_") {
                problem = check_value_type(c);
            } else if (keyword == "SG_MUL_VAL_" && !c.done()) {
                problem = "extended multiplexing (SG_MUL_VAL_) is not supported";
            }
        } else if (in_block) {
            // A damaged SG_ line must not silently make a signal disappear.
            problem = "unexpected line inside a BO_ block (expected an SG_ line)";
        }
        // Anything else outside a block belongs to a section that does not affect decoding.
        if (!problem.empty()) {
            return ParseError{st.line, std::move(problem)};
        }
    }
    if (dbc.messages.empty()) {
        return ParseError{0, "no messages (BO_ lines) found: is this a DBC file?"};
    }
    return dbc;
}

} // namespace tl
