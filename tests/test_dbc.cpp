// The DBC reader, the bit extraction and the findings about decoded values.
#include <array>
#include <cstdint>
#include <random>
#include <string>
#include <vector>

#include "support.hpp"
#include "tracelite/dbc.hpp"
#include "tracelite/decode.hpp"

using namespace tl;

namespace {

Dbc load(std::string_view text) {
    Result<Dbc> r = parse_dbc(text);
    REQUIRE_MESSAGE(r.has_value(), (r ? std::string() : r.error().message));
    return std::move(r).value();
}

std::string example(const char *name) {
    std::ifstream in(std::string(TRACELITE_EXAMPLES_DIR) + "/" + name, std::ios::binary);
    REQUIRE_MESSAGE(in.good(), name);
    std::ostringstream buffer;
    buffer << in.rdbuf();
    return buffer.str();
}

Signal make(std::size_t start, std::size_t length, bool big_endian, bool is_signed = false) {
    Signal s;
    s.start = start;
    s.length = length;
    s.big_endian = big_endian;
    s.is_signed = is_signed;
    return s;
}

std::int64_t signed_raw(const std::vector<std::uint8_t> &data, const Signal &s) {
    return static_cast<std::int64_t>(extract_raw(data, s));
}

// One message, one signal, to put a single line under test.
std::string one_signal(std::string_view signal_line) {
    return "BO_ 100 M: 8 N\n " + std::string(signal_line) + "\n";
}

} // namespace

TEST_CASE("the rover DBC loads") {
    const Dbc dbc = load(example("rover.dbc"));
    REQUIRE(dbc.messages.size() == 4);
    const Message *battery = dbc.find(0x201, false);
    REQUIRE(battery != nullptr);
    CHECK(battery->name == "BatteryStatus");
    CHECK(battery->size == 6);
    REQUIRE(battery->signals.size() == 3);
    const Signal &current = battery->signals.at(1);
    CHECK(current.name == "PackCurrent");
    CHECK(current.start == 23);
    CHECK(current.length == 16);
    CHECK(current.big_endian);
    CHECK(current.is_signed);
    CHECK(current.factor == 0.01);
    CHECK(current.offset == 0.0);
    CHECK(current.minimum == -10.0);
    CHECK(current.maximum == 40.0);
    CHECK(current.unit == "A");
    const Message *heartbeat = dbc.find(0x18FF0100, true); // written 2566848768: bit 31 set
    REQUIRE(heartbeat != nullptr);
    CHECK(heartbeat->extended);
    CHECK(dbc.find(0x18FF0100, false) == nullptr);
    const Message *wheels = dbc.find(0x301, false);
    REQUIRE(wheels != nullptr);
    CHECK_FALSE(wheels->signals.at(0).has_range()); // [0|0]
}

TEST_CASE("comments, long strings and the NS_ list are not mistaken for signals") {
    const Dbc dbc = load("\xEF\xBB\xBFVERSION \"\"\r\n"
                         "NS_ :\r\n\tNS_DESC_\r\n\tCM_\r\n\tSG_MUL_VAL_\r\n\tSIG_VALTYPE_\r\n"
                         "\tBO_TX_BU_\r\n"
                         "BS_:\r\n"
                         "BU_: A B\r\n"
                         "// a comment with a \" quote in it\r\n"
                         "BO_ 100 M: 8 A // and one after a statement\r\n"
                         "\r\n"
                         " SG_ one:0|8@1+(1,0)[0|0]\"\" B\r\n"
                         " SG_ two : 15|8@0- (+2.5E-1,-4e1) [-1e2|1e2] \"a \\\" b\" A, B\r\n"
                         "CM_ \"a comment over\r\n"
                         " SG_ fake : 0|8@1+ (1,0) [0|0] \"\" B\r\n"
                         "BO_ 5 alsofake: 8 A\r\n"
                         "lines // not a comment here\";\r\n"
                         "BA_DEF_ \"x\" ENUM \"a\",\r\n \"b\";\r\n"
                         "VAL_ 100 one 0 \"off\" 1 \"on\" ;\r\n"
                         "SIG_VALTYPE_ 100 one : 0;\r\n");
    REQUIRE(dbc.messages.size() == 1);
    const Message &m = dbc.messages.begin()->second;
    REQUIRE(m.signals.size() == 2);
    CHECK(m.signals.at(0).name == "one");
    CHECK(m.signals.at(1).factor == 0.25);
    CHECK(m.signals.at(1).offset == -40.0);
    CHECK(m.signals.at(1).unit == "a \" b");
}

TEST_CASE("signals that belong to no message are skipped") {
    const Dbc dbc = load("BO_ 3221225472 VECTOR__INDEPENDENT_SIG_MSG: 0 Vector__XXX\n"
                         " SG_ lost : 0|8@1+ (1,0) [0|0] \"\" Vector__XXX\n"
                         "BO_ 100 M: 8 N\n");
    CHECK(dbc.messages.size() == 1);
}

TEST_CASE("bad DBC input is refused with the line number and a reason") {
    struct Bad {
        std::string text;
        std::size_t line;
        std::string_view reason;
    };
    const std::string ok = "SG_ a : 0|8@1+ (1,0) [0|0] \"\" X";
    const std::vector<Bad> cases = {
        {"", 0, "no messages"},
        {"hello world\n", 0, "no messages"},
        {"BO_\n", 1, "expected: BO_"},
        {"BO_ x M: 8 N\n", 1, "expected: BO_"},
        {"BO_ 100 M 8 N\n", 1, "expected: BO_"},
        {"BO_ 100 M: eight N\n", 1, "expected: BO_"},
        {"BO_ 100 M: 8 N extra\n", 1, "expected: BO_"},
        {"BO_ -1 M: 8 N\n", 1, "expected: BO_"},
        {"BO_ 4294967296 M: 8 N\n", 1, "expected: BO_"},
        {"BO_ 2048 M: 8 N\n", 1, "11 bits"},
        {"BO_ 2684354560 M: 8 N\n", 1, "29 bits"},
        {"BO_ 100 M: 65 N\n", 1, "CAN FD"},
        {"BO_ 100 M: 8 N\nBO_ 100 Other: 8 N\n", 2, "appears twice"},
        {ok + "\n", 1, "outside a BO_"},
        {"BO_ 100 M: 8 N\nCM_ \"x\";\n " + ok + "\n", 3, "outside a BO_"},
        {"BO_ 100 M: 8 N\n SG- a : 0|8@1+ (1,0) [0|0] \"\" X\n", 2, "unexpected line"},
        {one_signal("SG_"), 2, "signal name"},
        {one_signal("SG_ a M : 0|8@1+ (1,0) [0|0] \"\" X"), 2, "multiplexed"},
        {one_signal("SG_ a m0 : 0|8@1+ (1,0) [0|0] \"\" X"), 2, "multiplexed"},
        {one_signal("SG_ a m1M : 0|8@1+ (1,0) [0|0] \"\" X"), 2, "multiplexed"},
        {one_signal("SG_ a 0|8@1+ (1,0) [0|0] \"\" X"), 2, "multiplexed"},
        {one_signal("SG_ a = 0|8@1+ (1,0) [0|0] \"\" X"), 2, "':'"},
        {one_signal("SG_ a : 0 8@1+ (1,0) [0|0] \"\" X"), 2, "start|length@"},
        {one_signal("SG_ a : 0|8x@1+ (1,0) [0|0] \"\" X"), 2, "start|length@"},
        {one_signal("SG_ a : 0|8@2+ (1,0) [0|0] \"\" X"), 2, "byte order"},
        {one_signal("SG_ a : 0|8@1* (1,0) [0|0] \"\" X"), 2, "'+' or '-'"},
        {one_signal("SG_ a : 0|8@1+ (1) [0|0] \"\" X"), 2, "(factor,offset)"},
        {one_signal("SG_ a : 0|8@1+ (+-1,0) [0|0] \"\" X"), 2, "(factor,offset)"},
        {one_signal("SG_ a : 0|8@1+ (1,0) 0|0 \"\" X"), 2, "[min|max]"},
        {one_signal("SG_ a : 0|8@1+ (1,0) [0|1e999] \"\" X"), 2, "[min|max]"},
        {one_signal("SG_ a : 0|8@1+ (1,0) [0|0] unit X"), 2, "unit in quotes"},
        {one_signal("SG_ a : 0|8@1+ (1,0) [0|0] \"\" X ;"), 2, "node names"},
        {one_signal("SG_ a : 0|0@1+ (1,0) [0|0] \"\" X"), 2, "1 to 64 bits"},
        {one_signal("SG_ a : 0|65@1+ (1,0) [0|0] \"\" X"), 2, "1 to 64 bits"},
        {one_signal("SG_ a : 57|8@1+ (1,0) [0|0] \"\" X"), 2, "does not fit"},
        {one_signal("SG_ a : 56|9@0+ (1,0) [0|0] \"\" X"), 2, "does not fit"},
        {one_signal("SG_ a : 18446744073709551615|8@1+ (1,0) [0|0] \"\" X"), 2, "does not fit"},
        {one_signal("SG_ a : 0|8@1+ (inf,0) [0|0] \"\" X"), 2, "finite"},
        {one_signal("SG_ a : 0|8@1+ (1,nan) [0|0] \"\" X"), 2, "finite"},
        {one_signal("SG_ a : 0|8@1+ (1,0) [5|1] \"\" X"), 2, "minimum is above"},
        {one_signal(ok + "\n " + ok), 3, "appears twice"},
        {one_signal(ok) + "CM_ \"never closed\n", 3, "never closed"},
        {one_signal(ok) + "SIG_VALTYPE_ 100 a : 1;\n", 3, "floating point"},
        {one_signal(ok) + "SIG_VALTYPE_ 100 a 2;\n", 3, "floating point"},
        {one_signal(ok) + "SIG_VALTYPE_ 100 : 1;\n", 3, "expected: SIG_VALTYPE_"},
        {one_signal(ok) + "SG_MUL_VAL_ 100 a b 1-1;\n", 3, "extended multiplexing"},
    };
    for (const Bad &bad : cases) {
        CAPTURE(bad.text);
        const Result<Dbc> r = parse_dbc(bad.text);
        REQUIRE_FALSE(r.has_value());
        CHECK(r.error().line == bad.line);
        CHECK_MESSAGE(r.error().message.find(bad.reason) != std::string::npos, r.error().message);
    }
}

TEST_CASE("a message may hold 512 signals and no more") {
    std::string text = "BO_ 100 M: 8 N\n";
    for (std::size_t i = 0; i < Dbc::kMaxSignals; ++i) {
        text += " SG_ s" + std::to_string(i) + " : 0|1@1+ (1,0) [0|0] \"\" X\n";
    }
    CHECK(parse_dbc(text).has_value());
    text += " SG_ one_more : 0|1@1+ (1,0) [0|0] \"\" X\n";
    CHECK_FALSE(parse_dbc(text).has_value());
}

TEST_CASE("units are made safe to print") {
    const auto unit_of = [](const std::string &written) {
        const Dbc dbc = load(one_signal("SG_ a : 0|8@1+ (1,0) [0|0] \"" + written + "\" X"));
        return dbc.messages.begin()->second.signals.at(0).unit;
    };
    CHECK(unit_of("\xB0"
                  "C") == "\xC2\xB0"
                          "C");               // Latin-1 degree sign becomes UTF-8
    CHECK(unit_of("\xC2\xB0") == "\xC2\xB0"); // UTF-8 is kept
    CHECK(unit_of("\xE2\x84\x83") == "\xE2\x84\x83");
    CHECK(unit_of("\x1B[2J") == "?[2J");        // no terminal escape sequences
    CHECK(unit_of("\x9B") == "?");              // nor the one-byte Latin-1 form
    CHECK(unit_of("\xC2\x9B") == "?");          // nor its UTF-8 form
    CHECK(unit_of("\xED\xA0\x80").size() == 5); // a surrogate is not UTF-8: read as Latin-1
}

TEST_CASE("Intel byte order: the start bit is the lowest bit and numbers go up") {
    CHECK(extract_raw(std::vector<std::uint8_t>{0xB0, 0x5A}, make(4, 12, false)) == 0x5AB);
    CHECK(extract_raw(std::vector<std::uint8_t>{1, 2, 3, 4, 5, 6, 7, 8}, make(0, 64, false)) ==
          0x0807060504030201ULL);
    CHECK(extract_raw(std::vector<std::uint8_t>{0, 0, 0x80}, make(23, 1, false)) == 1);
}

TEST_CASE(
    "Motorola byte order: the start bit is the highest bit, then the next byte from the top") {
    CHECK(extract_raw(std::vector<std::uint8_t>{0x12, 0x34}, make(7, 16, true)) == 0x1234);
    CHECK(extract_raw(std::vector<std::uint8_t>{0xFA, 0xBC}, make(3, 12, true)) == 0xABC);
    // byte 1 bits 4..0 are 10110, then byte 2 bits 7..3 are 11011
    CHECK(extract_raw(std::vector<std::uint8_t>{0x00, 0x16, 0xD8}, make(12, 10, true)) ==
          0b1011011011);
    CHECK(extract_raw(std::vector<std::uint8_t>{1, 2, 3, 4, 5, 6, 7, 8}, make(7, 64, true)) ==
          0x0102030405060708ULL);
}

TEST_CASE("signed signals are sign extended at every length") {
    CHECK(signed_raw({0x0F}, make(0, 4, false, true)) == -1);
    CHECK(signed_raw({0x07}, make(0, 4, false, true)) == 7);
    CHECK(signed_raw({0x80, 0x00}, make(7, 12, true, true)) == -2048);
    CHECK(signed_raw({0x01}, make(0, 1, false, true)) == -1);
    const std::vector<std::uint8_t> ones(8, 0xFF);
    for (std::size_t length = 1; length <= 64; ++length) {
        CAPTURE(length);
        CHECK(signed_raw(ones, make(0, length, false, true)) == -1);
        CHECK(signed_raw(ones, make(7, length, true, true)) == -1);
    }
    CHECK(extract_raw(ones, make(0, 64, false)) == ~std::uint64_t{0});
    Signal s = make(0, 8, false, true);
    s.factor = 0.5;
    s.offset = 10;
    CHECK(physical_value(extract_raw(std::vector<std::uint8_t>{0xFE}, s), s) == 9.0);
}

TEST_CASE("bytes_needed: how long a frame must be for the signal to be in it") {
    CHECK(bytes_needed(make(0, 8, false)) == 1);
    CHECK(bytes_needed(make(1, 8, false)) == 2);
    CHECK(bytes_needed(make(7, 8, true)) == 1);
    CHECK(bytes_needed(make(6, 8, true)) == 2);
    CHECK(bytes_needed(make(3, 12, true)) == 2);
    CHECK(bytes_needed(make(511, 1, false)) == 64);
}

TEST_CASE("the range check allows for floating point, and [0|0] means no range") {
    Signal s = make(0, 8, false);
    s.factor = 0.1;
    s.maximum = 0.3;
    CHECK_FALSE(out_of_range(3 * 0.1, s)); // 0.30000000000000004
    CHECK(out_of_range(4 * 0.1, s));
    CHECK(out_of_range(-1 * 0.1, s));
    s.factor = -0.1;
    s.minimum = -0.3;
    s.maximum = 0;
    CHECK_FALSE(out_of_range(3 * -0.1, s));
    CHECK(out_of_range(4 * -0.1, s));
    s.minimum = 0;
    CHECK_FALSE(out_of_range(1e30, s));
}

TEST_CASE("the decoder reports a value when it leaves its range, and the total at the end") {
    const Dbc dbc = load(one_signal("SG_ a : 0|8@1+ (1,0) [10|20] \"V\" X"));
    SignalDecoder decoder(dbc);
    FindingSink sink;
    std::uint64_t seen = 0;
    for (const char *line : {"(1.0) can0 064#0F", "(1.1) can0 064#15", "(1.2) can0 064#16",
                             "(1.3) can0 064#14", "(1.4) can0 064#09", "(1.5) can1 064#15"}) {
        const Event e = support::event_of(line);
        seen += decoder.decode(std::get<CanFrame>(e), sink).size();
    }
    decoder.finish(sink);
    CHECK(seen == 6);
    CHECK(decoder.values() == 6);
    CHECK(decoder.values_outside() == 4);
    // left the range at 1.1 and again at 1.4 on can0, and at 1.5 on can1
    CHECK(support::count_findings(sink, Severity::Error, "can-signal-range") == 3);
    CHECK(support::count_findings(sink, Severity::Info, "can-signal-range",
                                  "on can0: 3 of 5 values") == 1);
    CHECK(support::count_findings(sink, Severity::Info, "can-signal-range") == 1);
}

TEST_CASE("short frames, unknown ids, remote frames and the standard or extended difference") {
    const Dbc dbc = load("BO_ 100 M: 4 N\n"
                         " SG_ low : 0|8@1+ (1,0) [0|0] \"\" X\n"
                         " SG_ high : 16|16@1+ (1,0) [0|0] \"\" X\n");
    SignalDecoder decoder(dbc);
    FindingSink sink;
    const auto feed = [&](const char *line) {
        const Event e = support::event_of(line);
        return decoder.decode(std::get<CanFrame>(e), sink).size();
    };
    CHECK(feed("(1.0) can0 064#01020304") == 2);
    CHECK(feed("(1.1) can0 064#0102030405060708") == 2); // extra bytes are ignored
    CHECK(feed("(1.2) can0 064#0102") == 1);             // only `low` is there
    CHECK(feed("(1.3) can0 064#") == 0);
    CHECK(feed("(1.4) can0 00000064#01020304") == 0); // extended 0x64 is another frame
    CHECK(feed("(1.5) can0 065#01") == 0);
    CHECK(feed("(1.6) can0 064#R4") == 0);
    decoder.finish(sink);
    CHECK(decoder.frames_decoded() == 4);
    CHECK(decoder.frames_unknown() == 2);
    CHECK(support::count_findings(sink, Severity::Warning, "can-signal-length",
                                  "1 of its 2 signals") == 1);
    CHECK(support::count_findings(sink, Severity::Info, "can-signal-length", "2 frames") == 1);
}

// The fuzz-style test: damage the example file at random, many times. Every result must be a
// refusal with a reason, or a database that is safe to decode. The sanitizer build of this test
// catches reads outside the frame. A fixed seed makes a failure repeatable.
TEST_CASE("mangled DBC files are refused or load safely, and never crash") {
    const std::string good = example("rover.dbc");
    static constexpr char kJunk[] = "BOSG_CM0123456789-+.eE|@:()[],\"\\/ \n\r\t;mM\0\xff\xb0";
    constexpr std::string_view junk(kJunk, sizeof(kJunk) - 1); // includes the zero byte inside
    std::mt19937 rng(20261222);
    std::size_t refused = 0;
    std::size_t loaded = 0;
    std::size_t broken_promises = 0;
    for (int round = 0; round < 20000; ++round) {
        std::string text = good;
        const std::size_t edits = 1 + rng() % 6;
        for (std::size_t e = 0; e < edits && !text.empty(); ++e) {
            const std::size_t at = rng() % text.size();
            const std::size_t n = 1 + rng() % 40;
            switch (rng() % 6) {
            case 0:
                text[at] = junk[rng() % junk.size()];
                break;
            case 1:
                text.erase(at, n);
                break;
            case 2:
                text.insert(at, 1, junk[rng() % junk.size()]);
                break;
            case 3:
                text.insert(at, text.substr(rng() % text.size(), n)); // repeat a piece
                break;
            case 4:
                text.insert(at, std::to_string(rng()) + std::to_string(rng())); // huge numbers
                break;
            default:
                text.resize(at + 1); // cut the file off
                break;
            }
        }
        const Result<Dbc> r = parse_dbc(text);
        if (!r) {
            ++refused;
            broken_promises += r.error().message.empty() ? 1U : 0U;
            continue;
        }
        ++loaded;
        for (const auto &[key, message] : r.value().messages) {
            std::vector<std::uint8_t> data(message.size); // exact size, so ASan sees an over-read
            for (std::uint8_t &byte : data) {
                byte = static_cast<std::uint8_t>(rng());
            }
            for (const Signal &s : message.signals) {
                if (s.length < 1 || s.length > 64 || bytes_needed(s) > data.size()) {
                    ++broken_promises;
                    continue;
                }
                const double value = physical_value(extract_raw(data, s), s);
                static_cast<void>(out_of_range(value, s));
            }
        }
    }
    CHECK(broken_promises == 0);
    // the damage must reach both outcomes, or the test is not testing much
    CHECK(refused > 2000);
    CHECK(loaded > 2000);
}
