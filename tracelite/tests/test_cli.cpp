#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "support.hpp"
#include "tracelite/cli.hpp"
#include "tracelite/report.hpp"

using namespace tl;
using namespace std::chrono_literals;

namespace {

struct Outcome {
    int code{0};
    std::string out;
    std::string err;
};

Outcome run(std::vector<std::string_view> args, const std::string &stdin_text = "") {
    std::istringstream in(stdin_text);
    std::ostringstream out;
    std::ostringstream err;
    Outcome o;
    o.code = run_cli(args, in, out, err);
    o.out = out.str();
    o.err = err.str();
    return o;
}

std::string data(const char *name) {
    return std::string(TRACELITE_TEST_DATA_DIR) + "/" + name;
}

// A small strict JSON syntax checker, so the --format json output is tested as JSON and not as
// "text that looks like it". It accepts objects, arrays, strings, numbers, true/false/null.
class JsonChecker {
  public:
    explicit JsonChecker(std::string_view s) : s_(s) {
    }
    bool valid() {
        skip();
        if (!value()) {
            return false;
        }
        skip();
        return pos_ == s_.size();
    }

  private:
    void skip() {
        while (pos_ < s_.size() && std::isspace(static_cast<unsigned char>(s_[pos_])) != 0) {
            ++pos_;
        }
    }
    bool literal(std::string_view word) {
        if (s_.substr(pos_, word.size()) == word) {
            pos_ += word.size();
            return true;
        }
        return false;
    }
    bool value() {
        if (pos_ >= s_.size()) {
            return false;
        }
        const char c = s_[pos_];
        if (c == '{') {
            return object();
        }
        if (c == '[') {
            return array();
        }
        if (c == '"') {
            return string();
        }
        if (c == 't') {
            return literal("true");
        }
        if (c == 'f') {
            return literal("false");
        }
        if (c == 'n') {
            return literal("null");
        }
        return number();
    }
    bool digits() {
        const std::size_t start = pos_;
        while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_])) != 0) {
            ++pos_;
        }
        return pos_ > start;
    }
    // -12, 6.5, 1e+300
    bool number() {
        static_cast<void>(literal("-"));
        if (!digits()) {
            return false;
        }
        if (literal(".") && !digits()) {
            return false;
        }
        if (literal("e") || literal("E")) {
            static_cast<void>(literal("+") || literal("-"));
            return digits();
        }
        return true;
    }
    bool string() {
        ++pos_; // opening quote
        while (pos_ < s_.size()) {
            const char c = s_[pos_++];
            if (c == '"') {
                return true;
            }
            if (static_cast<unsigned char>(c) < 0x20U) {
                return false; // raw control characters are not allowed
            }
            if (c == '\\') {
                if (pos_ >= s_.size()) {
                    return false;
                }
                const char e = s_[pos_++];
                if (e == 'u') {
                    pos_ += 4;
                } else if (std::string_view("\"\\/bfnrt").find(e) == std::string_view::npos) {
                    return false;
                }
            }
        }
        return false;
    }
    bool array() {
        ++pos_;
        skip();
        if (pos_ < s_.size() && s_[pos_] == ']') {
            ++pos_;
            return true;
        }
        while (true) {
            skip();
            if (!value()) {
                return false;
            }
            skip();
            if (pos_ < s_.size() && s_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (pos_ < s_.size() && s_[pos_] == ']') {
                ++pos_;
                return true;
            }
            return false;
        }
    }
    bool object() {
        ++pos_;
        skip();
        if (pos_ < s_.size() && s_[pos_] == '}') {
            ++pos_;
            return true;
        }
        while (true) {
            skip();
            if (pos_ >= s_.size() || s_[pos_] != '"' || !string()) {
                return false;
            }
            skip();
            if (pos_ >= s_.size() || s_[pos_++] != ':') {
                return false;
            }
            skip();
            if (!value()) {
                return false;
            }
            skip();
            if (pos_ < s_.size() && s_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (pos_ < s_.size() && s_[pos_] == '}') {
                ++pos_;
                return true;
            }
            return false;
        }
    }
    std::string_view s_;
    std::size_t pos_{0};
};

} // namespace

TEST_CASE("the JSON checker itself rejects bad JSON") {
    CHECK(JsonChecker(R"({"a": [1, 2, {"b": "c\n"}], "d": true})").valid());
    CHECK_FALSE(JsonChecker(R"({"a": [1, 2})").valid());
    CHECK_FALSE(JsonChecker(R"({"a" 1})").valid());
    CHECK_FALSE(JsonChecker("{\"a\": \"line\nbreak\"}").valid());
    CHECK_FALSE(JsonChecker(R"({"a": 1,})").valid());
    CHECK_FALSE(JsonChecker(R"({"a": 1} x)").valid());
}

TEST_CASE("--help and --version") {
    const Outcome help = run({"--help"});
    CHECK(help.code == kExitOk);
    CHECK(help.out.find("usage:") != std::string::npos);
    const Outcome version = run({"--version"});
    CHECK(version.code == kExitOk);
    CHECK(version.out == "tracelite 0.1.0\n");
}

TEST_CASE("usage errors exit with 2 and explain themselves") {
    for (const auto &args : std::vector<std::vector<std::string_view>>{
             {},
             {"frobnicate", "x"},
             {"check"},
             {"check", "--rate"},
             {"check", "--rate", "bogus", "-"},
             {"check", "--period", "0x100", "-"},
             {"check", "--storm", "1/5ms", "-"},
             {"check", "--storm", "x", "-"},
             {"check", "--fail-on", "maybe", "-"},
             {"check", "--format", "xml", "-"},
             {"check", "--i2c-max-khz", "fast", "-"},
             {"check", "--nonsense", "-"},
             {"stats", "--rate", "0x100:1/1ms", "-"},
         }) {
        const Outcome o = run(args);
        CHECK(o.code == kExitUsage);
        CHECK_FALSE(o.err.empty());
    }
    const Outcome missing = run({"check", "/definitely/not/here.log"});
    CHECK(missing.code == kExitUsage);
    CHECK(missing.err.find("cannot open") != std::string::npos);
}

TEST_CASE("argument value parsers") {
    CHECK(parse_id_text("0x100").value() == 0x100);
    CHECK(parse_id_text("7e8").value() == 0x7E8);
    CHECK(parse_id_text("1FFFFFFF").value() == 0x1FFFFFFF);
    CHECK_FALSE(parse_id_text("20000000"));
    CHECK_FALSE(parse_id_text("0x"));
    CHECK_FALSE(parse_id_text("zz"));
    CHECK(parse_duration("50").value() == 50ms);
    CHECK(parse_duration("50ms").value() == 50ms);
    CHECK(parse_duration("250us").value() == 250us);
    CHECK_FALSE(parse_duration("0"));
    CHECK_FALSE(parse_duration("-5ms"));
    CHECK_FALSE(parse_duration("5s"));
    CHECK_FALSE(parse_duration(""));
    const RateLimit r = parse_rate_spec("0x100:10/50ms").value();
    CHECK(r.id == 0x100);
    CHECK(r.max_count == 10);
    CHECK(r.window == 50ms);
    CHECK_FALSE(parse_rate_spec("0x100:0/50ms"));
    CHECK_FALSE(parse_rate_spec("0x100:300/50ms"));
    CHECK_FALSE(parse_rate_spec("0x100:10"));
    const PeriodSpec p = parse_period_spec("0x100:10ms").value();
    CHECK(p.period == 10ms);
    CHECK(p.tolerance_percent == 20);
    CHECK(parse_period_spec("0x100:10ms:5").value().tolerance_percent == 5);
    CHECK_FALSE(parse_period_spec("0x100:10ms:101"));
    CHECK_FALSE(parse_period_spec("0x100:10ms:5:1"));
}

TEST_CASE("check reads standard input with '-' and the exit code follows --fail-on") {
    const std::string log = "0.1 i2c0 START\n0.2 i2c0 ADDR 33 W NACK\n0.3 i2c0 STOP\n"; // an error
    const Outcome def = run({"check", "-"}, log);
    CHECK(def.code == kExitFindings);
    CHECK(def.out.find("[error]") != std::string::npos);
    CHECK(def.out.find("no device answered address 0x33") != std::string::npos);
    CHECK(run({"check", "--fail-on", "critical", "-"}, log).code == kExitOk);
    CHECK(run({"check", "--fail-on", "info", "-"}, log).code == kExitFindings);
    const std::string quiet = "(0.1) can0 123#01\n";
    CHECK(run({"check", "-"}, quiet).code == kExitOk);
    CHECK(run({"check", "-"}, quiet).out.find("no findings") != std::string::npos);
}

TEST_CASE("lines that are not understood make check fail, and are shown with their line number") {
    const Outcome o = run({"check", "-"}, "(0.1) can0 123#01\nnot a log line\n");
    CHECK(o.code == kExitFindings);
    CHECK(o.out.find("line 2: not understood") != std::string::npos);
    CHECK(run({"check", "--fail-on", "critical", "-"}, "garbage\n").code == kExitOk);
}

TEST_CASE("check options reach the rules") {
    const std::string burst = "(0.001) can0 100#\n(0.002) can0 100#\n(0.003) can0 100#\n";
    CHECK(run({"check", "-"}, burst).out.find("can-rate") == std::string::npos);
    const Outcome o = run({"check", "--rate", "0x100:2/10ms", "--fail-on", "warning", "-"}, burst);
    CHECK(o.out.find("can-rate") != std::string::npos);
    CHECK(o.code == kExitFindings);
    const Outcome p = run({"check", "--period", "0x100:1ms", "--fail-on", "warning", "-"},
                          "(0.000) can0 100#\n(0.010) can0 100#\n");
    CHECK(p.out.find("can-period") != std::string::npos);
    const Outcome speed =
        run({"check", "--i2c-max-khz", "50", "--fail-on", "warning", "-"},
            "0.000010 i2c0 START\n0.000100 i2c0 ADDR 48 W ACK\n"
            "0.000190 i2c0 DATA 01 ACK\n0.000280 i2c0 DATA 02 ACK\n0.000290 i2c0 STOP\n");
    CHECK(speed.out.find("i2c-timing") != std::string::npos);
}

TEST_CASE("canlite's bus demo through the command line") {
    const Outcome o = run({"check", "--period", "0x100:10ms", data("canlite-bus-demo.log")});
    CHECK(o.code == kExitFindings); // it has an error storm (error) and a bus-off (critical)
    CHECK(o.out.find("went bus-off") != std::string::npos);
    CHECK(o.out.find("summary: 73 lines, 65 events (28 CAN frames, 34 error frames, 3 node state "
                     "notes, 0 I2C events), 0 lines not understood") != std::string::npos);
    CHECK(run({"check", "--fail-on", "critical", "--period", "0x100:10ms",
               data("canlite-bus-demo.log")})
              .code == kExitFindings);
}

TEST_CASE("canlite's I2C trace and the kernel capture are clean") {
    CHECK(run({"check", "--fail-on", "info", data("canlite-i2c-sensor.trace")}).code == kExitOk);
    CHECK(run({"check", "--fail-on", "warning", data("canlite-vcan-isotp-excerpt.log")}).code ==
          kExitOk);
}

TEST_CASE("several files in one run, worst exit code wins") {
    const Outcome o =
        run({"check", data("canlite-i2c-sensor.trace"), data("canlite-bus-demo.log")});
    CHECK(o.code == kExitFindings);
    CHECK(o.out.find("tracelite check") != std::string::npos);
    CHECK(o.out.rfind("tracelite check") > o.out.find("tracelite check")); // two headings
}

TEST_CASE("json output is valid JSON, also with awkward text") {
    for (const char *file :
         {"canlite-bus-demo.log", "canlite-i2c-sensor.trace", "canlite-vcan-isotp-excerpt.log"}) {
        const Outcome o = run({"check", "--format", "json", "--period", "0x100:10ms", data(file)});
        CHECK_MESSAGE(JsonChecker(o.out).valid(), file << "\n" << o.out);
        CHECK(o.out.find("\"findings\"") != std::string::npos);
    }
    // a line that is not understood has quotes and a backslash in the message path
    const Outcome o = run({"check", "--format", "json", "-"}, "(0.1) can0 \"12\\#\n\x01\n");
    CHECK(JsonChecker(o.out).valid());
    CHECK(json_escape("a\"b\\c\n\t\x01") == "a\\\"b\\\\c\\n\\t\\u0001");
}

TEST_CASE("stats and dump") {
    const Outcome s = run({"stats", data("canlite-bus-demo.log")});
    CHECK(s.code == kExitOk);
    CHECK(s.out.find("0x100") != std::string::npos);
    CHECK(s.out.find("0x7E8") != std::string::npos);
    const Outcome i = run({"stats", data("canlite-i2c-sensor.trace")});
    CHECK(i.out.find("0x48") != std::string::npos);
    const Outcome d = run({"dump", data("canlite-vcan-isotp-excerpt.log")});
    CHECK(d.code == kExitOk);
    CHECK(d.out.find("FD+BRS id=0x1FFFFFF0 len=64") != std::string::npos);
    CHECK(d.out.find("RTR id=0x321") != std::string::npos);
    const Outcome states = run({"dump", data("canlite-bus-demo.log")});
    CHECK(states.out.find("STATE node=0 bus-off") != std::string::npos);
    CHECK(states.out.find("ERROR classes=0x40 bus-off") != std::string::npos);
    CHECK(run({"dump", "-"}, "junk\n").code == kExitFindings);
}

TEST_CASE("a file is closed again: reading the same file many times works") {
    for (int i = 0; i < 300; ++i) {
        CHECK(run({"stats", data("canlite-i2c-sensor.trace")}).code == kExitOk);
    }
}

TEST_CASE("format_time") {
    CHECK(format_time(Timestamp(0)) == "0.000000");
    CHECK(format_time(Timestamp(1'234'567)) == "1.234567");
    CHECK(format_time(Timestamp(5)) == "0.000005");
}

// ---- added after the first coverage run (scripts/coverage.sh), which showed these paths unused
// ----

TEST_CASE("bad ids, windows and periods inside option values are usage errors") {
    for (const auto &args : std::vector<std::vector<std::string_view>>{
             {"check", "--rate", "zz:5/10ms", "-"},
             {"check", "--rate", "0x100:5/bogus", "-"},
             {"check", "--period", "zz:10ms", "-"},
             {"check", "--period", "0x100:soon", "-"},
             {"check", "--storm", "5/bogus", "-"},
         }) {
        const Outcome o = run(args);
        CHECK(o.code == kExitUsage);
        CHECK_FALSE(o.err.empty());
    }
}

TEST_CASE("--fail-on error and --format text are accepted") {
    const std::string one_frame = "(0.1) can0 123#01\n";
    CHECK(run({"check", "--fail-on", "error", "-"}, one_frame).code == kExitOk);
    const Outcome text = run({"check", "--format", "json", "--format", "text", "-"}, one_frame);
    CHECK(text.code == kExitOk);
    CHECK(text.out.find("tracelite check") != std::string::npos); // the last --format wins: text
}

TEST_CASE("a path that cannot be read as a file is reported, not ignored") {
    const std::string dir = std::filesystem::temp_directory_path().string();
    const Outcome o = run({"check", dir});
    CHECK(o.code == kExitUsage);
    CHECK_FALSE(o.err.empty());
}

TEST_CASE("dump shows every kind of I2C event and the CAN-FD flags") {
    const Outcome i2c = run({"dump", data("canlite-i2c-sensor.trace")});
    CHECK(i2c.code == kExitOk);
    CHECK(i2c.out.find("I2C START") != std::string::npos);
    CHECK(i2c.out.find("I2C RSTART") != std::string::npos);
    CHECK(i2c.out.find("I2C STOP") != std::string::npos);
    CHECK(i2c.out.find("I2C ADDR 0x48 W ACK") != std::string::npos);
    CHECK(i2c.out.find("I2C DATA 0x01 ACK") != std::string::npos);
    const Outcome fd = run({"dump", "-"}, "(0.5) can0 123##3AABB\n");
    CHECK(fd.out.find("FD+BRS+ESI") != std::string::npos);
}

TEST_CASE("many lines that are not understood: the list is cut and the rest is counted") {
    std::string junk;
    for (std::size_t i = 0; i < ParseSummary::kMaxStoredErrors + 20; ++i) {
        junk += "garbage\n";
    }
    const Outcome o = run({"check", "-"}, junk);
    CHECK(o.code == kExitFindings);
    CHECK(o.out.find("more lines not understood") != std::string::npos);
}

TEST_CASE("stats for an id seen once says so") {
    const Outcome o = run({"stats", "-"}, "(0.1) can0 123#01\n");
    CHECK(o.out.find("(single frame)") != std::string::npos);
}

TEST_CASE("json_escape covers carriage return and low control characters") {
    CHECK(json_escape("a\rb\x1f") == "a\\rb\\u001f");
}

TEST_CASE("the parser names the reason for ids and FD frames it refuses") {
    const Outcome big = run({"dump", "-"}, "(0.1) can0 40000000#01\n");
    CHECK((big.out + big.err).find("29-bit id above 0x1FFFFFFF") != std::string::npos);
    const Outcome fd = run({"dump", "-"}, "(0.1) can0 123##\n");
    CHECK((fd.out + fd.err).find("flag digit") != std::string::npos);
}

TEST_CASE("to_string of every enum value, and of a value that is not one") {
    CHECK(to_string(I2cKind::Start) == "START");
    CHECK(to_string(I2cKind::RepeatedStart) == "RSTART");
    CHECK(to_string(I2cKind::Address) == "ADDR");
    CHECK(to_string(I2cKind::Data) == "DATA");
    CHECK(to_string(I2cKind::Stop) == "STOP");
    CHECK(to_string(static_cast<I2cKind>(99)) == "unknown");
    CHECK(to_string(NodeState::ErrorActive) == "error-active");
    CHECK(to_string(NodeState::ErrorPassive) == "error-passive");
    CHECK(to_string(NodeState::BusOff) == "bus-off");
    CHECK(to_string(static_cast<NodeState>(99)) == "unknown");
    CHECK(to_string(static_cast<Severity>(99)) == "unknown");
}

// ---- decode ------------------------------------------------------------------------------------

namespace {

std::string example(const char *name) {
    return std::string(TRACELITE_EXAMPLES_DIR) + "/" + name;
}

// A file in the temporary folder that is removed again.
struct TempFile {
    std::filesystem::path path;
    TempFile(const char *name, const std::string &text)
        : path(std::filesystem::temp_directory_path() / name) {
        std::ofstream(path, std::ios::binary) << text;
    }
    ~TempFile() {
        std::filesystem::remove(path);
    }
    TempFile(const TempFile &) = delete;
    TempFile &operator=(const TempFile &) = delete;
    TempFile(TempFile &&) = delete;
    TempFile &operator=(TempFile &&) = delete;
};

} // namespace

TEST_CASE("decode prints the rover values and marks the ones outside their range") {
    const Outcome o = run({"decode", "--dbc", example("rover.dbc"), example("rover.log")});
    CHECK(o.code == kExitFindings);
    CHECK(o.err.empty());
    CHECK(o.out.find("0.001000 can0 MotorStatus.LeftSpeed = 1500 rpm\n") != std::string::npos);
    CHECK(o.out.find("0.301000 can0 MotorStatus.LeftSpeed = -600 rpm\n") != std::string::npos);
    CHECK(o.out.find("MotorStatus.MotorCurrent = 42.5 A  <-- outside [0|40]\n") !=
          std::string::npos);
    CHECK(o.out.find("BatteryStatus.PackVoltage = 19.2 V  <-- outside [19.8|25.2]\n") !=
          std::string::npos);
    CHECK(o.out.find("BatteryStatus.PackCurrent = -2.4 A\n") != std::string::npos);
    CHECK(o.out.find("Heartbeat.EStop = 1\n") != std::string::npos); // no unit, no space
    CHECK(o.out.find("BatteryStatus has 4 data bytes") != std::string::npos);
    CHECK(o.out.find("summary: 20 lines, 14 frames decoded, 1 with an id not in the DBC, 40 "
                     "values (3 outside their range), 0 lines not understood; findings: 0 "
                     "critical, 2 error, 1 warning, 1 info\n") != std::string::npos);
}

TEST_CASE("decode exit codes follow --fail-on, and a clean log is 0") {
    const std::string dbc = example("rover.dbc");
    const std::string good = "(0.1) can0 101#DC05C8054E082000\n";
    const Outcome clean = run({"decode", "--dbc", dbc, "--fail-on", "info", "-"}, good);
    CHECK(clean.code == kExitOk);
    CHECK(clean.out.find("0 critical, 0 error, 0 warning, 0 info") != std::string::npos);
    CHECK(run({"decode", "--dbc", dbc, "--fail-on", "critical", example("rover.log")}).code ==
          kExitOk);
    CHECK(run({"decode", "--dbc", dbc, "-"}, "junk\n").code == kExitFindings);
}

TEST_CASE("decode --format json is valid JSON with raw values") {
    const std::string dbc = example("rover.dbc");
    const Outcome o = run({"decode", "--dbc", dbc, "--format", "json", example("rover.log")});
    CHECK_MESSAGE(JsonChecker(o.out).valid(), o.out);
    CHECK(o.out.find("\"signal\": \"LeftSpeed\", \"raw\": -600, \"value\": -600") !=
          std::string::npos);
    CHECK(o.out.find("\"outside_range\": true") != std::string::npos);
    CHECK(o.out.find("\"frames_unknown_id\": 1") != std::string::npos);
    const Outcome empty = run({"decode", "--dbc", dbc, "--format", "json", "-"}, "");
    CHECK(JsonChecker(empty.out).valid());

    // a unit with a quote and a backslash, and a value too large for a double
    const TempFile odd("tracelite_odd.dbc",
                       "BO_ 100 M: 8 N\n SG_ a : 0|64@1+ (1e300,0) [0|0] \"\\\"\\x\" X\n");
    const Outcome big = run({"decode", "--dbc", odd.path.string(), "--format", "json", "-"},
                            "(0.1) can0 064#FFFFFFFFFFFFFFFF\n");
    CHECK_MESSAGE(JsonChecker(big.out).valid(), big.out);
    CHECK(big.out.find("\"raw\": 18446744073709551615, \"value\": null") != std::string::npos);
}

TEST_CASE("decode usage errors and bad DBC files") {
    const std::string dbc = example("rover.dbc");
    for (const auto &args : std::vector<std::vector<std::string_view>>{
             {"decode", "-"},
             {"decode", "--dbc"},
             {"decode", "--dbc", ""},
             {"decode", "--dbc", dbc, "--dbc", dbc, "-"},
             {"decode", "--dbc", dbc},
             {"decode", "--dbc", dbc, "--rate", "0x100:1/1ms", "-"},
             {"check", "--dbc", dbc, "-"},
             {"stats", "--format", "json", "-"},
         }) {
        const Outcome o = run(args);
        CHECK(o.code == kExitUsage);
        CHECK_FALSE(o.err.empty());
    }
    const Outcome missing = run({"decode", "--dbc", "/definitely/not/here.dbc", "-"});
    CHECK(missing.code == kExitUsage);
    CHECK(missing.err.find("cannot open") != std::string::npos);

    const TempFile broken("tracelite_broken.dbc", "BO_ 100 M: 8 N\n SG_ a : 0|99@1+\n");
    const Outcome bad = run({"decode", "--dbc", broken.path.string(), "-"});
    CHECK(bad.code == kExitUsage);
    CHECK(bad.out.empty());
    CHECK(bad.err.find("tracelite_broken.dbc: line 2: signal a: expected") != std::string::npos);

    const TempFile empty("tracelite_empty.dbc", "");
    const Outcome none = run({"decode", "--dbc", empty.path.string(), "-"});
    CHECK(none.code == kExitUsage);
    CHECK(none.err.find("no messages") != std::string::npos);
}

TEST_CASE("cli: JSON output stays valid UTF-8 when the log is not") {
    const std::string log = "0.001 i2c0 \xff\xfe\n(1.0) c\xffn 20000040#00\n";
    const Outcome o = run({"check", "--format", "json", "-"}, log);
    CHECK(o.out.find('\xff') == std::string::npos);
    CHECK(o.out.find('\xfe') == std::string::npos);
    CHECK(o.out.find("\xef\xbf\xbd") != std::string::npos); // U+FFFD
    CHECK(JsonChecker(o.out).valid());
}

TEST_CASE("cli: stats keeps each I2C bus's transaction apart") {
    const Outcome o = run({"stats", "-"}, "0.001 i2c0 START\n0.002 i2c0 ADDR 48 W ACK\n"
                                          "0.003 i2c1 START\n0.004 i2c1 ADDR 50 R ACK\n"
                                          "0.005 i2c0 DATA 01 ACK\n0.006 i2c0 STOP\n"
                                          "0.007 i2c1 DATA 02 NACK\n0.008 i2c1 STOP\n");
    CHECK(o.out.find("0x48             1       0              1           0") != std::string::npos);
    CHECK(o.out.find("0x50             1       0              0           1") != std::string::npos);
}

TEST_CASE("cli: dump says how many bad lines it did not list") {
    std::string log;
    for (int i = 0; i < 150; ++i) {
        log += "x\n";
    }
    const Outcome o = run({"dump", "-"}, log);
    CHECK(o.out.find("and 50 more lines not understood") != std::string::npos);
}
