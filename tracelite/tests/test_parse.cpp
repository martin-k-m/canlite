#include <format>
#include <sstream>
#include <string>

#include "support.hpp"

using namespace tl;
using namespace std::chrono_literals;

TEST_CASE("a classic CAN frame") {
    const Event e = support::event_of("(12.345678) can0 123#DEADBEEF");
    const auto *f = std::get_if<CanFrame>(&e);
    REQUIRE(f != nullptr);
    CHECK(f->t == Timestamp(12'345'678));
    CHECK(f->iface.view() == "can0");
    CHECK(f->id == 0x123);
    CHECK_FALSE(f->extended);
    CHECK_FALSE(f->fd);
    CHECK_FALSE(f->remote);
    CHECK(f->len == 4);
    CHECK(f->data[0] == 0xDE);
    CHECK(f->data[3] == 0xEF);
}

TEST_CASE("empty data, lower case hex, 8 data bytes") {
    const Event a = support::event_of("(0.000001) can0 7FF#");
    CHECK(std::get<CanFrame>(a).len == 0);
    const Event b = support::event_of("(0.000002) can1 0a1#aabbccddeeff0011");
    CHECK(std::get<CanFrame>(b).len == 8);
    CHECK(std::get<CanFrame>(b).data[7] == 0x11);
    CHECK(std::get<CanFrame>(b).iface.view() == "can1");
}

TEST_CASE("extended id has eight hex digits") {
    const Event e = support::event_of("(1.000000) can0 1ABCDE01#A0A1A2");
    const auto &f = std::get<CanFrame>(e);
    CHECK(f.extended);
    CHECK(f.id == 0x1ABCDE01);
    CHECK(f.len == 3);
}

TEST_CASE("remote frames") {
    const Event e = support::event_of("(1.0) can0 321#R");
    CHECK(std::get<CanFrame>(e).remote);
    CHECK(std::get<CanFrame>(e).len == 0);
    const Event e2 = support::event_of("(1.0) can0 321#R4");
    CHECK(std::get<CanFrame>(e2).remote);
    CHECK(std::get<CanFrame>(e2).len == 4);
    CHECK_FALSE(tl::parse_line("(1.0) can0 321#R9").has_value());
}

TEST_CASE("FD frames carry two hash signs and a flag digit") {
    const Event e = support::event_of("(1.0) can0 456##1000102030405060708090A0B");
    const auto &f = std::get<CanFrame>(e);
    CHECK(f.fd);
    CHECK(f.brs);
    CHECK_FALSE(f.esi);
    CHECK(f.len == 12);
    const Event e2 = support::event_of("(1.0) can0 456##3AA");
    CHECK(std::get<CanFrame>(e2).brs);
    CHECK(std::get<CanFrame>(e2).esi);
    CHECK(std::get<CanFrame>(support::event_of("(1.0) can0 456##0")).len == 0);
    CHECK_FALSE(tl::parse_line("(1.0) can0 456##4AA").has_value()); // flag bit 4 does not exist
    CHECK_FALSE(tl::parse_line("(1.0) can0 456##1000102030405060708")
                    .has_value()); // 9 bytes: no such FD length
}

TEST_CASE("error frames") {
    const Event e = support::event_of("(0.090328) can0 20000088#0000000000000000");
    const auto *err = std::get_if<CanError>(&e);
    REQUIRE(err != nullptr);
    CHECK(err->classes == (can_err::kProtocol | can_err::kBusError));
    CHECK(err->has(can_err::kBusError));
    CHECK_FALSE(err->has(can_err::kBusOff));
    const Event off = support::event_of("(0.137390) can0 20000040#0000000000000000");
    CHECK(std::get<CanError>(off).has(can_err::kBusOff));
}

TEST_CASE("time stamps") {
    auto time = [](std::string_view line) { return time_of(support::event_of(line)); };
    CHECK(time("(0.000001) can0 123#") == 1us);
    CHECK(time("(1.5) can0 123#") == 1'500'000us);
    CHECK(time("(1609459200.000123) can0 123#") == Timestamp(1'609'459'200'000'123LL));
    CHECK(time("(0.1234567) can0 123#") == 123'456us); // digits after the sixth are dropped
    CHECK(time("0.000092 i2c0 STOP") == 92us);
    CHECK(time("5 i2c0 STOP") == 5'000'000us);
}

TEST_CASE("node state comments") {
    const Event e = support::event_of("# (0.133454) can0 node 0 is now error-passive");
    const auto *n = std::get_if<NodeStateNote>(&e);
    REQUIRE(n != nullptr);
    CHECK(n->t == Timestamp(133'454));
    CHECK(n->node == 0);
    CHECK(n->state == NodeState::ErrorPassive);
    CHECK(std::get<NodeStateNote>(support::event_of("# (1.0) can0 node 2 is now bus-off")).state ==
          NodeState::BusOff);
    CHECK(std::get<NodeStateNote>(support::event_of("# (1.0) can0 node 2 is now error-active"))
              .state == NodeState::ErrorActive);
    CHECK_FALSE(tl::parse_line("# (1.0) can0 node 2 is now sleeping").has_value());
}

TEST_CASE("other comments and blank lines are skipped, not errors") {
    for (const char *line :
         {"", "   ", "# canlite can_bus_demo: simulated bus", "# 1: engine frames",
          "# (not a time) can0 node 0 is now bus-off", "#"}) {
        const auto parsed = tl::parse_line(line);
        REQUIRE_MESSAGE(parsed.has_value(), line);
        CHECK_MESSAGE(!parsed.value().has_value(), line);
    }
}

TEST_CASE("I2C lines") {
    const Event a = support::event_of("0.000092 i2c0 ADDR 48 W ACK");
    const auto &addr = std::get<I2cEvent>(a);
    CHECK(addr.kind == I2cKind::Address);
    CHECK(addr.value == 0x48);
    CHECK_FALSE(addr.read);
    CHECK(addr.ack);
    CHECK(addr.bus.view() == "i2c0");
    CHECK(std::get<I2cEvent>(support::event_of("0.000282 i2c0 ADDR 50 R NACK")).read);
    CHECK_FALSE(std::get<I2cEvent>(support::event_of("0.000282 i2c0 ADDR 50 R NACK")).ack);
    const Event data_event = support::event_of("0.000372 i2c0 DATA A0 NACK");
    const auto &data = std::get<I2cEvent>(data_event);
    CHECK(data.kind == I2cKind::Data);
    CHECK(data.value == 0xA0);
    CHECK_FALSE(data.ack);
    CHECK(std::get<I2cEvent>(support::event_of("0.1 i2c0 START")).kind == I2cKind::Start);
    CHECK(std::get<I2cEvent>(support::event_of("0.1 i2c0 RSTART")).kind == I2cKind::RepeatedStart);
    CHECK(std::get<I2cEvent>(support::event_of("0.1 i2c0 STOP")).kind == I2cKind::Stop);
}

TEST_CASE("line endings and spaces") {
    CHECK(tl::parse_line("(1.0) can0 123#AB\r").has_value());
    CHECK(std::get<CanFrame>(support::event_of("   (1.0)   can0    123#AB  ")).len == 1);
    CHECK(std::get<I2cEvent>(support::event_of("\t0.1 i2c0 STOP\r")).kind == I2cKind::Stop);
}

TEST_CASE("bad lines are errors with a line number and a reason") {
    struct Case {
        const char *line;
        const char *reason_contains;
    };
    const Case cases[] = {
        {"hello", "not a candump line"},
        {"(1.0 can0 123#AB", "closing"},
        {"(x.0) can0 123#AB", "time stamp"},
        {"(1.) can0 123#AB", "time stamp"},
        {"(1.0) can0", "expected"},
        {"(1.0) can0 123", "'#'"},
        {"(1.0) can0 12#AB", "3 hex digits"},
        {"(1.0) can0 8FF#AB", "above 0x7FF"},
        {"(1.0) can0 12G#AB", "hexadecimal"},
        {"(1.0) can0 123#ABC", "whole bytes"},
        {"(1.0) can0 123#ZZ", "hexadecimal"},
        {"(1.0) can0 123#001122334455667788", "more than 8"},
        {"(1.0) can0 123#AB extra", "unexpected"},
        {"(1.0) can0 FFFFFFFF#AB", "bits above"},
        {"1.0 i2c0 ADDR 48 X ACK", "R or W"},
        {"1.0 i2c0 ADDR 80 W ACK", "above 0x7F"},
        {"1.0 i2c0 ADDR 4 W ACK", "two hex digits"},
        {"1.0 i2c0 DATA 12 MAYBE", "ACK or NACK"},
        {"1.0 i2c0 DANCE", "unknown I2C event"},
        {"1.0 i2c0", "expected"},
        {"1.0 i2c0 STOP now", "unexpected"},
        {"1x.0 i2c0 STOP", "time stamp"},
    };
    for (const Case &c : cases) {
        const auto parsed = tl::parse_line(c.line, 7);
        REQUIRE_MESSAGE(!parsed.has_value(), c.line);
        CHECK_MESSAGE(parsed.error().line == 7, c.line);
        CHECK_MESSAGE(parsed.error().message.find(c.reason_contains) != std::string::npos,
                      c.line << " -> " << parsed.error().message);
    }
}

TEST_CASE("a Result holds a value or an error, not both") {
    tl::Result<int> ok(5);
    CHECK(ok);
    CHECK(ok.value() == 5);
    CHECK(ok.value_or(9) == 5);
    tl::Result<int> bad(tl::ParseError{3, "no"});
    CHECK_FALSE(bad);
    CHECK(bad.error().line == 3);
    CHECK(bad.value_or(9) == 9);
    CHECK_THROWS_AS((void)bad.value(), std::bad_variant_access);
    CHECK_THROWS_AS((void)ok.error(), std::bad_variant_access);
}

TEST_CASE("Name keeps up to 15 characters and never allocates") {
    CHECK(tl::Name("can0").view() == "can0");
    CHECK(tl::Name("a-very-long-interface-name").view() == "a-very-long-int");
    CHECK(tl::Name().empty());
    CHECK(tl::Name("x") == tl::Name("x"));
    CHECK(tl::Name("x") < tl::Name("y"));
}

TEST_CASE("parse_text counts lines, events, skipped lines and errors") {
    const std::string text = "# header\n"
                             "(0.000001) can0 123#01\n"
                             "\n"
                             "(0.000002) can0 12#01\n" // bad
                             "0.000003 i2c0 START\n"
                             "garbage\n"               // bad
                             "(0.000004) can0 123#02"; // no newline at the end
    std::size_t seen = 0;
    const tl::ParseSummary s = tl::parse_text(text, [&](const tl::Event &) { ++seen; });
    CHECK(s.lines == 7);
    CHECK(s.events == 3);
    CHECK(seen == 3);
    CHECK(s.skipped == 2);
    CHECK(s.error_count == 2);
    REQUIRE(s.errors.size() == 2);
    CHECK(s.errors[0].line == 4);
    CHECK(s.errors[1].line == 6);
}

TEST_CASE("only the first 100 errors are kept, all are counted") {
    std::string text;
    for (int i = 0; i < 250; ++i) {
        text += "junk\n";
    }
    const tl::ParseSummary s = tl::parse_text(text, [](const tl::Event &) {});
    CHECK(s.error_count == 250);
    CHECK(s.errors.size() == tl::ParseSummary::kMaxStoredErrors);
}

TEST_CASE("canlite's sample logs parse without a single error") {
    struct Expect {
        const char *file;
        std::size_t lines;
        std::size_t events;
    };
    std::size_t total_errors = 0;
    for (const char *file :
         {"canlite-bus-demo.log", "canlite-i2c-sensor.trace", "canlite-vcan-isotp-excerpt.log"}) {
        const std::string text = support::read_data_file(file);
        const tl::ParseSummary s = tl::parse_text(text, [](const tl::Event &) {});
        total_errors += s.error_count;
        CHECK_MESSAGE(s.events > 20, file);
        CHECK_MESSAGE(s.error_count == 0, file);
    }
    CHECK(total_errors == 0);
}

TEST_CASE("every line a CAN frame can print parses back to the same frame") {
    // A tiny deterministic generator: format random frames the way candump -L does, parse them,
    // compare. This is a round-trip property, not a list of examples.
    std::uint64_t state = 0x9E3779B97F4A7C15ULL;
    auto next = [&] {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        return state;
    };
    for (int i = 0; i < 5000; ++i) {
        tl::CanFrame f;
        f.t = Timestamp(static_cast<std::int64_t>(next() % 4'000'000'000'000ULL));
        f.iface = tl::Name("can0");
        f.extended = (next() & 1U) != 0U;
        f.id = static_cast<std::uint32_t>(next()) & (f.extended ? 0x1FFFFFFFU : 0x7FFU);
        f.fd = (next() % 4U) == 0U;
        static const std::uint8_t kFdLengths[] = {0, 1, 8, 12, 16, 20, 24, 32, 48, 64};
        f.len =
            f.fd ? kFdLengths[next() % sizeof(kFdLengths)] : static_cast<std::uint8_t>(next() % 9U);
        f.brs = f.fd && (next() & 1U) != 0U;
        f.esi = f.fd && (next() & 1U) != 0U;
        for (std::uint8_t k = 0; k < f.len; ++k) {
            f.data[k] = static_cast<std::uint8_t>(next());
        }
        std::string line =
            std::format("({}.{:06}) can0 ", f.t.count() / 1'000'000, f.t.count() % 1'000'000);
        line += f.extended ? std::format("{:08X}", f.id) : std::format("{:03X}", f.id);
        line += f.fd ? std::format("##{}", (f.brs ? 1 : 0) | (f.esi ? 2 : 0)) : "#";
        for (std::uint8_t k = 0; k < f.len; ++k) {
            line += std::format("{:02X}", f.data[k]);
        }
        const auto parsed = tl::parse_line(line);
        REQUIRE_MESSAGE(parsed.has_value(), line);
        REQUIRE_MESSAGE(parsed.value().has_value(), line);
        CHECK_MESSAGE(std::get<tl::CanFrame>(*parsed.value()) == f, line);
    }
}

TEST_CASE("damaged lines never crash the parser") {
    // Take real lines, damage them in seeded random ways, parse. Any result is fine; the point is
    // that nothing crashes, and (under the sanitizers) nothing reads out of bounds.
    const std::string sample = support::read_data_file("canlite-bus-demo.log") +
                               support::read_data_file("canlite-i2c-sensor.trace");
    std::uint64_t state = 12345;
    auto next = [&] {
        state = state * 6364136223846793005ULL + 1442695040888963407ULL;
        return state >> 33;
    };
    std::size_t parsed_ok = 0;
    std::size_t parsed_bad = 0;
    for (int round = 0; round < 20000; ++round) {
        std::string line = sample.substr(next() % (sample.size() - 80), 10 + next() % 70);
        const unsigned damage = static_cast<unsigned>(next() % 4);
        for (unsigned d = 0; d <= damage && !line.empty(); ++d) {
            const std::size_t at = next() % line.size();
            switch (next() % 4) {
            case 0:
                line[at] = static_cast<char>(next() & 0xFF);
                break;
            case 1:
                line.erase(at, 1);
                break;
            case 2:
                line.insert(at, 1, static_cast<char>(' ' + next() % 90));
                break;
            default:
                line.resize(at);
                break;
            }
        }
        const auto r = tl::parse_line(line, 1);
        (r.has_value() ? parsed_ok : parsed_bad)++;
    }
    CHECK(parsed_ok > 100);  // the damage is not so heavy that nothing survives
    CHECK(parsed_bad > 100); // and not so light that nothing is rejected
}

TEST_CASE("read_all returns every byte, across chunk sizes") {
    for (const std::size_t size : {0U, 1U, 65535U, 65536U, 65537U, 200000U}) {
        const std::string text(size, 'x');
        std::istringstream in(text);
        std::string out = "old contents are replaced";
        CHECK(tl::read_all(in, out));
        CHECK(out.size() == size);
        CHECK(out == text);
    }
}

TEST_CASE(
    "ids at the edge of the 11-bit and the 29-bit range (added after the first mutation run)") {
    CHECK(tl::parse_line("(0.1) can0 7FF#01").has_value());
    CHECK_FALSE(tl::parse_line("(0.1) can0 800#01").has_value());
    CHECK_FALSE(tl::parse_line("(0.1) can0 FFF#01").has_value());
    CHECK(tl::parse_line("(0.1) can0 1FFFFFFF#01").has_value());
}
