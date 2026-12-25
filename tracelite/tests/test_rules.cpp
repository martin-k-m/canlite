#include <format>
#include <limits>
#include <string>

#include "support.hpp"

using namespace tl;
using namespace std::chrono_literals;
using support::count_findings;
using support::count_rule;
using support::run_rules;

namespace {

// n frames of `id`, every `period_us` microseconds starting at `start_us`
std::string periodic(std::uint32_t id, std::int64_t start_us, std::int64_t period_us, int n,
                     const char *data = "0102030405060708") {
    std::string out;
    for (int i = 0; i < n; ++i) {
        const std::int64_t t = start_us + i * period_us;
        out += std::format("({}.{:06}) can0 {:03X}#{}\n", t / 1'000'000, t % 1'000'000, id, data);
    }
    return out;
}

} // namespace

// ---- can-rate ----------------------------------------------------------------

TEST_CASE("rate: a burst inside the window is reported once") {
    Config c;
    c.rates.push_back({0x100, 3, 10ms}); // at most 3 per 10 ms
    // 5 frames 1 ms apart: the 4th is one too many; the 5th is still over but reported once
    auto run = run_rules(periodic(0x100, 1000, 1000, 5), c);
    CHECK(count_findings(run.findings(), Severity::Warning, "can-rate", "4 frames within") == 1);
    CHECK(count_rule(run.findings(), "can-rate") == 1);
}

TEST_CASE("rate: slow enough frames pass, and a second burst is reported again") {
    Config c;
    c.rates.push_back({0x100, 3, 10ms});
    std::string log = periodic(0x100, 0, 5000, 10); // 5 ms apart: never 4 within 10 ms
    log += periodic(0x100, 100'000, 1000, 5);       // burst 1
    log += periodic(0x100, 200'000, 1000, 5);       // burst 2 after a quiet time
    auto run = run_rules(log, c);
    CHECK(count_rule(run.findings(), "can-rate") == 2);
}

TEST_CASE("rate: the limit is exact") {
    Config c;
    c.rates.push_back({0x100, 3, 10ms});
    // 4 frames spanning exactly 10 ms: (t4 - t1) == window -> too many
    CHECK(count_rule(run_rules(periodic(0x100, 0, 10000 / 3 + 1, 4), c).findings(), "can-rate") ==
          0);
    CHECK(count_rule(run_rules(periodic(0x100, 0, 3333, 4), c).findings(), "can-rate") == 1);
    // exactly on the edge: 0, 2500, 5000, 10000 -> span 10000 <= 10000
    CHECK(count_rule(run_rules("(0.000000) can0 100#\n(0.002500) can0 100#\n(0.005000) can0 100#\n"
                               "(0.010000) can0 100#\n",
                               c)
                         .findings(),
                     "can-rate") == 1);
    // one microsecond more: fine
    CHECK(count_rule(run_rules("(0.000000) can0 100#\n(0.002500) can0 100#\n(0.005000) can0 100#\n"
                               "(0.010001) can0 100#\n",
                               c)
                         .findings(),
                     "can-rate") == 0);
}

TEST_CASE("rate: other ids are not counted") {
    Config c;
    c.rates.push_back({0x100, 2, 10ms});
    std::string log = periodic(0x200, 0, 100, 50);
    CHECK(count_rule(run_rules(log, c).findings(), "can-rate") == 0);
}

// ---- can-period --------------------------------------------------------------

TEST_CASE("period: on time frames are fine") {
    Config c;
    c.periods.push_back({0x100, 10ms, 20});
    auto run = run_rules(periodic(0x100, 0, 10'000, 20), c);
    CHECK(count_rule(run.findings(), "can-period") == 0);
}

TEST_CASE("period: late, early and missing frames") {
    Config c;
    c.periods.push_back({0x100, 10ms, 20});
    std::string log = periodic(0x100, 0, 10'000, 3); // 0, 10, 20 ms
    log += periodic(0x100, 50'000, 10'000, 2);       // 50, 60 ms: a 30 ms gap -> 2 missing
    log += periodic(0x100, 63'000, 10'000, 1);       // 63 ms: 3 ms after 60: early
    auto run = run_rules(log, c);
    CHECK(count_findings(run.findings(), Severity::Warning, "can-period", "late") == 1);
    CHECK(count_findings(run.findings(), Severity::Warning, "can-period",
                         "about 2 frames missing") == 1);
    CHECK(count_findings(run.findings(), Severity::Warning, "can-period", "early") == 1);
}

TEST_CASE("period: tolerance edges are inclusive") {
    Config c;
    c.periods.push_back({0x100, 10ms, 20}); // 8 to 12 ms is fine
    CHECK(count_rule(
              run_rules("(0.000000) can0 100#\n(0.012000) can0 100#\n(0.020000) can0 100#\n", c)
                  .findings(),
              "can-period") == 0);
    CHECK(count_rule(run_rules("(0.000000) can0 100#\n(0.012001) can0 100#\n", c).findings(),
                     "can-period") >= 1);
    CHECK(count_rule(run_rules("(0.000000) can0 100#\n(0.007999) can0 100#\n", c).findings(),
                     "can-period") >= 1);
}

TEST_CASE("period: an id that never appears is an error; one that goes silent is a warning") {
    Config c;
    c.periods.push_back({0x100, 10ms, 20});
    c.periods.push_back({0x300, 10ms, 20});
    std::string log = periodic(0x100, 0, 10'000, 3);
    log += periodic(0x200, 0, 10'000, 30); // the log goes on to 290 ms, 0x100 stopped at 20 ms
    auto run = run_rules(log, c);
    CHECK(count_findings(run.findings(), Severity::Error, "can-period", "never appears") == 1);
    CHECK(count_findings(run.findings(), Severity::Warning, "can-period", "stopped") == 1);
}

// ---- bus-off and error frames --------------------------------------------------

TEST_CASE("bus-off: the error frame and the state note are one finding") {
    const std::string log = "(0.100000) can0 20000040#0000000000000000\n"
                            "# (0.100000) can0 node 0 is now bus-off\n";
    auto run = run_rules(log);
    CHECK(count_findings(run.findings(), Severity::Critical, "can-bus-off", "went bus-off") == 1);
    CHECK(run.findings().count(Severity::Critical) == 1);
    // and with no recovery, the end of the log still shows it
    CHECK(count_findings(run.findings(), Severity::Error, "can-bus-off", "still bus-off") == 1);
}

TEST_CASE("bus-off: recovery is reported with its duration") {
    const std::string log = "# (0.100000) can0 node 0 is now bus-off\n"
                            "# (0.115000) can0 node 0 is now error-active\n";
    auto run = run_rules(log);
    CHECK(count_findings(run.findings(), Severity::Info, "can-bus-off",
                         "recovered from bus-off after 15.000 ms") == 1);
    CHECK(count_findings(run.findings(), Severity::Error, "can-bus-off", "still bus-off") == 0);
}

TEST_CASE("bus-off: error-passive is a warning") {
    auto run = run_rules("# (0.5) can0 node 3 is now error-passive\n");
    CHECK(count_findings(run.findings(), Severity::Warning, "can-bus-off", "node 3") == 1);
}

TEST_CASE("error frames: counted by class, first one reported") {
    const std::string log =
        "(0.001000) can0 20000020#0000000000000000\n" // ACK
        "(0.002000) can0 20000020#0000000000000000\n"
        "(0.003000) can0 20000088#0000000000000000\n"  // protocol + bus error
        "(0.004000) can0 20000004#0000000000000000\n"; // controller problem: other
    auto run = run_rules(log);
    CHECK(count_findings(run.findings(), Severity::Warning, "can-bus-off", "ACK error") == 1);
    CHECK(count_findings(
              run.findings(), Severity::Info, "can-bus-off",
              "4 error frames in total: 2 ACK errors, 1 protocol or bus errors, 1 other") == 1);
}

TEST_CASE("error storm: the threshold is a count inside a window") {
    Config c;
    c.storm_count = 5;
    c.storm_window = 2ms;
    std::string quick;
    std::string slow;
    for (int i = 0; i < 8; ++i) {
        quick += std::format("(0.{:06}) can0 20000088#0000000000000000\n", 1000 + i * 300);
        slow += std::format("(0.{:06}) can0 20000088#0000000000000000\n", 1000 + i * 3000);
    }
    CHECK(count_findings(run_rules(quick, c).findings(), Severity::Error, "can-bus-off",
                         "error storm") == 1);
    CHECK(count_findings(run_rules(slow, c).findings(), Severity::Error, "can-bus-off",
                         "error storm") == 0);
}

TEST_CASE("canlite's bus demo: the story it tells is the story tracelite finds") {
    Config c;
    c.periods.push_back({0x100, 10ms, 20});
    auto run = run_rules(support::read_data_file("canlite-bus-demo.log"), c);
    const auto &f = run.findings();
    CHECK(f.count(Severity::Critical) == 1);
    CHECK(count_findings(f, Severity::Critical, "can-bus-off", "went bus-off") == 1);
    CHECK(count_findings(f, Severity::Error, "can-bus-off", "error storm") == 1);
    CHECK(count_findings(f, Severity::Warning, "can-bus-off", "error-passive") == 1);
    CHECK(count_findings(f, Severity::Info, "can-bus-off", "recovered from bus-off") == 1);
    CHECK(count_findings(f, Severity::Warning, "can-period", "late") == 1);
    CHECK(count_findings(f, Severity::Info, "can-bus-off", "34 error frames in total") == 1);
    // sorted by time
    for (std::size_t i = 1; i < f.all().size(); ++i) {
        CHECK(f.all()[i - 1].t <= f.all()[i].t);
    }
}

// ---- duplicate ids -------------------------------------------------------------

TEST_CASE("duplicate id: a periodic id that changes length is suspicious") {
    std::string log = periodic(0x123, 0, 10'000, 12, "01020304");
    log += periodic(0x123, 120'000, 10'000, 1, "0102");
    auto run = run_rules(log);
    CHECK(count_findings(run.findings(), Severity::Warning, "can-duplicate-id",
                         "4 bytes, then 2 bytes") == 1);
}

TEST_CASE("duplicate id: an id that is not periodic is never judged (diagnostics, ISO-TP)") {
    // lengths vary and the gaps are all over the place: normal for request/response traffic
    std::string log;
    std::int64_t t = 0;
    const char *data[] = {"01", "0102", "010203", "01020304", "0102030405060708"};
    std::uint64_t s = 99;
    for (int i = 0; i < 60; ++i) {
        s = s * 6364136223846793005ULL + 1;
        t += 200 + static_cast<std::int64_t>((s >> 40) % 40'000);
        log += std::format("({}.{:06}) can0 7E0#{}\n", t / 1'000'000, t % 1'000'000,
                           data[(s >> 20) % 5]);
    }
    CHECK(count_rule(run_rules(log).findings(), "can-duplicate-id") == 0);
}

TEST_CASE("duplicate id: the same id on two interfaces, or standard against extended, is not") {
    std::string log = periodic(0x123, 0, 10'000, 12, "0102");
    log += "(0.130000) can1 123#01\n(0.131000) can0 00000123#01\n";
    CHECK(count_rule(run_rules(log).findings(), "can-duplicate-id") == 0);
}

TEST_CASE("duplicate id: two senders of one periodic id show as frames far too early") {
    // one sender every 10 ms, then a second sender joins and its frames land 1 ms after the first
    std::string log = periodic(0x100, 0, 10'000, 12);
    for (int i = 0; i < 6; ++i) {
        const std::int64_t t = 120'000 + i * 10'000;
        log += std::format(
            "(0.{:06}) can0 100#0102030405060708\n(0.{:06}) can0 100#0102030405060708\n", t,
            t + 1000);
    }
    auto run = run_rules(log);
    CHECK(count_findings(run.findings(), Severity::Warning, "can-duplicate-id",
                         "suspected: two nodes send this id") == 1);
}

TEST_CASE("duplicate id: normal jitter does not trigger it") {
    std::string log;
    std::int64_t t = 0;
    std::uint64_t s = 7;
    for (int i = 0; i < 200; ++i) {
        s = s * 6364136223846793005ULL + 1;
        t += 10'000 + static_cast<std::int64_t>((s >> 40) % 2000) - 1000; // 9 to 11 ms
        log += std::format("({}.{:06}) can0 100#0102030405060708\n", t / 1'000'000, t % 1'000'000);
    }
    CHECK(count_rule(run_rules(log).findings(), "can-duplicate-id") == 0);
}

// ---- I2C -----------------------------------------------------------------------

TEST_CASE("i2c ack: a NACKed address means nobody is there") {
    const std::string log =
        "0.000010 i2c0 START\n0.000100 i2c0 ADDR 33 W NACK\n0.000110 i2c0 STOP\n";
    auto run = run_rules(log);
    CHECK(count_findings(run.findings(), Severity::Error, "i2c-ack",
                         "no device answered address 0x33 (W)") == 1);
    CHECK(count_rule(run.findings(), "i2c-protocol") == 0);
}

TEST_CASE("i2c ack: a write byte refused by the device") {
    const std::string log =
        "0.000010 i2c0 START\n0.000100 i2c0 ADDR 48 W ACK\n0.000190 i2c0 DATA 01 ACK\n"
        "0.000280 i2c0 DATA 60 NACK\n0.000290 i2c0 STOP\n";
    auto run = run_rules(log);
    CHECK(count_findings(run.findings(), Severity::Warning, "i2c-ack", "refused byte 2 (0x60)") ==
          1);
}

TEST_CASE("i2c ack: a read ends with the master's NACK, and that is normal") {
    const std::string log =
        "0.000010 i2c0 START\n0.000100 i2c0 ADDR 48 R ACK\n0.000190 i2c0 DATA 60 ACK\n"
        "0.000280 i2c0 DATA A0 NACK\n0.000290 i2c0 STOP\n";
    auto run = run_rules(log);
    CHECK(count_rule(run.findings(), "i2c-ack") == 0);
}

TEST_CASE("i2c ack: a read that ends with an ACK, or goes on after a NACK") {
    const std::string acked_last =
        "0.000010 i2c0 START\n0.000100 i2c0 ADDR 48 R ACK\n0.000190 i2c0 DATA 60 ACK\n"
        "0.000290 i2c0 STOP\n";
    CHECK(count_findings(run_rules(acked_last).findings(), Severity::Warning, "i2c-ack",
                         "should be NACKed") == 1);
    const std::string continued =
        "0.000010 i2c0 START\n0.000100 i2c0 ADDR 48 R ACK\n0.000190 i2c0 DATA 60 NACK\n"
        "0.000280 i2c0 DATA A0 NACK\n0.000290 i2c0 STOP\n";
    CHECK(count_findings(run_rules(continued).findings(), Severity::Warning, "i2c-ack",
                         "kept reading") == 1);
}

TEST_CASE("i2c protocol: the legal orders pass") {
    const std::string log =
        "0.000010 i2c0 START\n0.000100 i2c0 ADDR 48 W ACK\n0.000190 i2c0 DATA 01 ACK\n"
        "0.000200 i2c0 RSTART\n0.000300 i2c0 ADDR 48 R ACK\n0.000390 i2c0 DATA 60 NACK\n"
        "0.000400 i2c0 STOP\n0.000500 i2c0 START\n0.000600 i2c0 ADDR 48 W ACK\n0.000610 i2c0 "
        "STOP\n";
    CHECK(count_rule(run_rules(log).findings(), "i2c-protocol") == 0);
}

TEST_CASE("i2c protocol: illegal orders are errors") {
    struct Case {
        const char *log;
        const char *message;
    };
    const Case cases[] = {
        {"0.1 i2c0 ADDR 48 W ACK\n0.2 i2c0 STOP\n", "address byte with no START"},
        {"0.1 i2c0 DATA 01 ACK\n0.2 i2c0 STOP\n", "data byte with no START"},
        {"0.1 i2c0 START\n0.2 i2c0 DATA 01 ACK\n0.3 i2c0 STOP\n", "data byte before any address"},
        {"0.1 i2c0 START\n0.2 i2c0 ADDR 48 W ACK\n0.3 i2c0 START\n0.4 i2c0 STOP\n",
         "START inside a transaction"},
        {"0.1 i2c0 RSTART\n0.2 i2c0 STOP\n", "repeated START outside"},
        {"0.1 i2c0 START\n0.2 i2c0 ADDR 48 W ACK\n0.3 i2c0 ADDR 49 W ACK\n0.4 i2c0 STOP\n",
         "second address byte"},
    };
    for (const Case &c : cases) {
        auto run = run_rules(c.log);
        CHECK_MESSAGE(count_findings(run.findings(), Severity::Error, "i2c-protocol", c.message) ==
                          1,
                      c.message);
    }
}

TEST_CASE("i2c protocol: STOP alone, an empty transaction, and a log cut off mid-transaction") {
    CHECK(count_findings(run_rules("0.1 i2c0 STOP\n").findings(), Severity::Warning, "i2c-protocol",
                         "STOP with no transaction") == 1);
    CHECK(count_findings(run_rules("0.1 i2c0 START\n0.2 i2c0 STOP\n").findings(), Severity::Warning,
                         "i2c-protocol", "empty transaction") == 1);
    CHECK(count_findings(run_rules("0.1 i2c0 START\n0.2 i2c0 ADDR 48 W ACK\n").findings(),
                         Severity::Warning, "i2c-protocol", "no STOP") == 1);
}

TEST_CASE("i2c protocol: buses are tracked separately") {
    const std::string log =
        "0.1 i2c0 START\n0.2 i2c1 START\n0.3 i2c0 ADDR 48 W ACK\n0.4 i2c1 ADDR 50 W ACK\n"
        "0.5 i2c0 STOP\n0.6 i2c1 STOP\n";
    CHECK(count_rule(run_rules(log).findings(), "i2c-protocol") == 0);
}

namespace {

// A transaction with n data bytes, each byte `byte_us` apart (nine clocks), after START and ADDR.
std::string i2c_write(int n, std::int64_t start_us, std::int64_t byte_us) {
    std::string out =
        std::format("{}.{:06} i2c0 START\n", start_us / 1'000'000, start_us % 1'000'000);
    std::int64_t t = start_us + byte_us;
    out += std::format("{}.{:06} i2c0 ADDR 48 W ACK\n", t / 1'000'000, t % 1'000'000);
    for (int i = 0; i < n; ++i) {
        t += byte_us;
        out += std::format("{}.{:06} i2c0 DATA {:02X} ACK\n", t / 1'000'000, t % 1'000'000, i);
    }
    t += 10;
    out += std::format("{}.{:06} i2c0 STOP\n", t / 1'000'000, t % 1'000'000);
    return out;
}

} // namespace

TEST_CASE(
    "i2c timing: 90 us per byte is 100 kHz and fine; 20 us per byte is 450 kHz and too fast") {
    CHECK(count_rule(run_rules(i2c_write(10, 1000, 90)).findings(), "i2c-timing") == 0);
    auto fast = run_rules(i2c_write(10, 1000, 20)); // 9 clocks in 20 us = 450 kHz
    CHECK(count_findings(fast.findings(), Severity::Warning, "i2c-timing", "450 kHz") == 1);
    Config relaxed;
    relaxed.i2c_max_khz = 1000.0;
    CHECK(count_rule(run_rules(i2c_write(10, 1000, 20), relaxed).findings(), "i2c-timing") == 0);
}

TEST_CASE("i2c timing: one slow byte among normal ones looks like clock stretching") {
    // 12 bytes of 90 us, then a 400 us byte
    std::string log = "0.000010 i2c0 START\n0.000100 i2c0 ADDR 48 W ACK\n";
    std::int64_t t = 100;
    for (int i = 0; i < 12; ++i) {
        t += 90;
        log += std::format("0.{:06} i2c0 DATA {:02X} ACK\n", t, i);
    }
    t += 400;
    log += std::format("0.{:06} i2c0 DATA FF ACK\n0.{:06} i2c0 STOP\n", t, t + 10);
    auto run = run_rules(log);
    CHECK(count_findings(run.findings(), Severity::Info, "i2c-timing",
                         "clock stretching suspected") == 1);
}

TEST_CASE("canlite's I2C sample trace is clean") {
    auto run = run_rules(support::read_data_file("canlite-i2c-sensor.trace"));
    CHECK(run.parse.error_count == 0);
    CHECK(run.findings().all().empty());
}

// ---- time order -------------------------------------------------------------------

TEST_CASE("time order: a time stamp that goes backwards is reported, per source") {
    const std::string log =
        "(0.000200) can0 123#\n(0.000100) can0 123#\n(0.000150) can1 123#\n(0.000300) can0 123#\n";
    auto run = run_rules(log);
    CHECK(count_findings(run.findings(), Severity::Warning, "time-order",
                         "time goes backwards on can0") == 1);
    CHECK(count_rule(run.findings(), "time-order") == 1);
}

TEST_CASE("time order: a flood of backwards stamps is capped at five reports") {
    std::string log;
    for (int i = 100; i > 0; --i) {
        log += std::format("(0.{:06}) can0 123#\n", i * 10);
    }
    CHECK(count_rule(run_rules(log).findings(), "time-order") == 5);
}

// ---- config ------------------------------------------------------------------------

TEST_CASE("Config::validate says what is wrong") {
    CHECK(Config{}.validate().empty());
    Config c;
    c.rates.push_back({0x100, 0, 10ms});
    CHECK_FALSE(c.validate().empty());
    c = Config{};
    c.rates.push_back({0x100, 300, 10ms});
    CHECK_FALSE(c.validate().empty());
    c = Config{};
    c.periods.push_back({0x100, 0ms, 20});
    CHECK_FALSE(c.validate().empty());
    c = Config{};
    c.periods.push_back({0x100, 10ms, 101});
    CHECK_FALSE(c.validate().empty());
    c = Config{};
    c.storm_count = 1;
    CHECK_FALSE(c.validate().empty());
    c = Config{};
    c.storm_count = 64;
    CHECK_FALSE(c.validate().empty());
    c = Config{};
    c.i2c_max_khz = 0;
    CHECK_FALSE(c.validate().empty());
    c = Config{};
    c.stretch_factor = 1.0;
    CHECK_FALSE(c.validate().empty());
}

// ---- the concept and the checker ------------------------------------------------------

namespace {

struct CountingRule {
    static constexpr std::string_view name = "counting";
    explicit CountingRule(const Config &) {
    }
    void on_event(const Event &, FindingSink &) {
        ++seen;
    }
    void finish(FindingSink &sink) {
        sink.add(Severity::Info, Timestamp{}, name, std::to_string(seen));
    }
    int seen{0};
};

struct NotARule {
    void on_event(const Event &) {
    }
};

static_assert(Rule<CountingRule>);
static_assert(ConfigurableRule<CountingRule>);
static_assert(!Rule<NotARule>);
static_assert(Rule<CanRateRule> && Rule<BusOffRule> && Rule<I2cTimingRule> && Rule<StatsRule>);

} // namespace

TEST_CASE("a custom rule plugs into the Checker without a base class") {
    Checker<CountingRule, TimeOrderRule> checker{Config{}};
    tl::parse_text("(0.1) can0 123#\n0.2 i2c0 STOP\n", [&](const Event &e) { checker.feed(e); });
    checker.finish();
    CHECK(checker.rule<CountingRule>().seen == 2);
    REQUIRE(checker.findings().all().size() == 1);
    CHECK(checker.findings().all()[0].message == "2");
}

TEST_CASE("stats: per id counts and gaps") {
    auto run = run_rules(periodic(0x100, 0, 10'000, 11) + periodic(0x200, 5000, 20'000, 3, "01"));
    const StatsRule &stats = run.checker.rule<StatsRule>();
    REQUIRE(stats.can_ids().size() == 2);
    const auto &s100 = stats.can_ids().at(CanIdKey{Name("can0"), 0x100, false});
    CHECK(s100.frames == 11);
    CHECK(s100.gap_us.count() == 10);
    CHECK(s100.gap_us.mean() == doctest::Approx(10000.0));
    CHECK(s100.gap_us.stddev() == doctest::Approx(0.0));
    CHECK(s100.min_len == 8);
    const auto &s200 = stats.can_ids().at(CanIdKey{Name("can0"), 0x200, false});
    CHECK(s200.max_len == 1);
    CHECK(stats.can_frames() == 14);
    CHECK(stats.first_time() == Timestamp(0));
}

TEST_CASE("stats: RunningStats matches the textbook numbers") {
    RunningStats r;
    for (const double x : {2.0, 4.0, 4.0, 4.0, 5.0, 5.0, 7.0, 9.0}) {
        r.add(x);
    }
    CHECK(r.count() == 8);
    CHECK(r.mean() == doctest::Approx(5.0));
    CHECK(r.stddev() == doctest::Approx(2.138089935)); // sample standard deviation
    CHECK(r.min() == 2.0);
    CHECK(r.max() == 9.0);
    CHECK(RunningStats{}.stddev() == 0.0);
}

TEST_CASE("stats: I2C addresses") {
    auto run = run_rules(support::read_data_file("canlite-i2c-sensor.trace"));
    const auto &addr = run.checker.rule<StatsRule>().i2c_addresses();
    REQUIRE(addr.size() == 1);
    CHECK(addr.at(0x48).transactions == 11);
    CHECK(addr.at(0x48).nacked == 0);
    CHECK(addr.at(0x48).bytes_written == 8);
    CHECK(addr.at(0x48).bytes_read == 10);
}

TEST_CASE("Config::validate refuses zero windows (added after the first coverage run)") {
    Config rate;
    rate.rates.push_back(RateLimit{0x100, 5, std::chrono::microseconds(0)});
    CHECK(rate.validate().find("window") != std::string::npos);
    Config storm;
    storm.storm_window = std::chrono::microseconds(0);
    CHECK(storm.validate().find("window") != std::string::npos);
}

// ---- boundaries, added after the first mutation run (scripts/mutation.py) showed that ----
// ---- changing these comparisons and constants did not make any test fail            ----

namespace {

std::string at(std::int64_t t_us, const char *rest) {
    return std::format("({}.{:06}) {}\n", t_us / 1'000'000, t_us % 1'000'000, rest);
}

// A 10 ms id 0x100 that the duplicate-id rule has learned: frames 0 to 110 ms.
std::string learned_100() {
    return periodic(0x100, 0, 10'000, 12);
}

} // namespace

TEST_CASE("period: silence is judged against period plus tolerance, not more") {
    Config c;
    c.periods.push_back({0x100, 10ms, 20}); // 12 ms is the limit
    // id 0x100 last seen at 0; the log ends at 12 ms (not over) or 13 ms (over)
    const std::string at12 = at(0, "can0 100#01") + at(12'000, "can0 200#01");
    const std::string at13 = at(0, "can0 100#01") + at(13'000, "can0 200#01");
    CHECK(count_findings(run_rules(at12, c).findings(), Severity::Warning, "can-period",
                         "stopped") == 0);
    CHECK(count_findings(run_rules(at13, c).findings(), Severity::Warning, "can-period",
                         "stopped") == 1);
}

TEST_CASE("error storm: exactly the configured count, exactly the window") {
    Config c;
    c.storm_count = 5;
    c.storm_window = 2ms;
    const char *err = "can0 20000088#0000000000000000";
    std::string exact; // 5 errors, first to last exactly 2 ms: a storm
    std::string over;  // 5 errors, first to last 2.001 ms: not a storm
    std::string four;  // only 4 errors, very close together: not a storm
    for (int i = 0; i < 5; ++i) {
        exact += at(1000 + i * 500, err);
        over += at(1000 + i * 500 + (i == 4 ? 1 : 0), err);
    }
    for (int i = 0; i < 4; ++i) {
        four += at(1000 + i * 10, err);
    }
    CHECK(count_findings(run_rules(exact, c).findings(), Severity::Error, "can-bus-off",
                         "error storm") == 1);
    CHECK(count_findings(run_rules(over, c).findings(), Severity::Error, "can-bus-off",
                         "error storm") == 0);
    CHECK(count_findings(run_rules(four, c).findings(), Severity::Error, "can-bus-off",
                         "error storm") == 0);
}

TEST_CASE("duplicate id: an id with one very long gap or one very short gap is not periodic") {
    // 7 gaps of 10 ms and one odd gap, then a frame of a different length. If the id were
    // judged periodic the length change would be reported; it must not be.
    for (const std::int64_t odd_gap : {25'000, 4'000}) { // above 2 x median, below half of it
        std::string log = periodic(0x100, 0, 10'000, 8); // 0 to 70 ms: 7 gaps
        const std::int64_t t8 = 70'000 + odd_gap;
        log += at(t8, "can0 100#0102030405060708");
        log += at(t8 + 10'000, "can0 100#0102"); // a different length
        CHECK_MESSAGE(count_rule(run_rules(log).findings(), "can-duplicate-id") == 0,
                      "odd gap " << odd_gap);
    }
}

TEST_CASE("duplicate id: frames only a little early are not far too early") {
    // learned at 10 ms, then an extra frame 4 ms after each regular one: the gaps are 4 and
    // 6 ms, which is early but not below a quarter of the period
    std::string log = learned_100();
    for (int i = 0; i < 6; ++i) {
        const std::int64_t t = 120'000 + i * 10'000;
        log += at(t, "can0 100#0102030405060708");
        log += at(t + 4000, "can0 100#0102030405060708");
    }
    CHECK(count_rule(run_rules(log).findings(), "can-duplicate-id") == 0);
}

TEST_CASE("duplicate id: one or two early frames are a burst, not two senders") {
    std::string log = learned_100();
    log += at(111'000, "can0 100#0102030405060708"); // early 1
    log += periodic(0x100, 120'000, 10'000, 2);
    log += at(131'000, "can0 100#0102030405060708"); // early 2
    log += at(140'000, "can0 100#0102030405060708");
    CHECK(count_findings(run_rules(log).findings(), Severity::Warning, "can-duplicate-id",
                         "suspected") == 0);
}

TEST_CASE("i2c timing: a slow byte is judged only after 8 normal bytes have been seen") {
    std::string log = "0.000010 i2c0 START\n0.000100 i2c0 ADDR 48 W ACK\n";
    std::int64_t t = 100;
    for (int i = 0; i < 5; ++i) { // only 5 normal bytes
        t += 90;
        log += std::format("0.{:06} i2c0 DATA {:02X} ACK\n", t, i);
    }
    t += 400;
    log += std::format("0.{:06} i2c0 DATA FF ACK\n0.{:06} i2c0 STOP\n", t, t + 10);
    CHECK(count_findings(run_rules(log).findings(), Severity::Info, "i2c-timing",
                         "clock stretching suspected") == 0);
}

// ---- two buses, restarts, limits (QA) ----------------------------------------

TEST_CASE("period and rate: the same id on two buses is two streams") {
    Config c;
    c.periods.push_back({0x100, 10ms, 20});
    c.rates.push_back({0x100, 1, 8ms});
    std::string log;
    for (int i = 0; i < 4; ++i) {
        log += std::format("(1.0{}0000) can0 100#00\n(1.0{}5000) can1 100#00\n", i, i);
    }
    auto run = run_rules(log, c);
    CHECK(count_rule(run.findings(), "can-period") == 0);
    CHECK(count_rule(run.findings(), "can-rate") == 0);
}

TEST_CASE("period: a stopped id names the bus it stopped on") {
    Config c;
    c.periods.push_back({0x100, 10ms, 20});
    auto run = run_rules("(1.000000) can0 100#00\n(1.000000) can1 100#00\n"
                         "(1.010000) can0 100#00\n(1.020000) can0 100#00\n"
                         "(1.030000) can0 100#00\n",
                         c);
    CHECK(count_findings(run.findings(), Severity::Warning, "can-period", "on can1") == 1);
    CHECK(count_rule(run.findings(), "can-period") == 1);
}

TEST_CASE("period: a stopped 29-bit frame is not named as the 11-bit one") {
    Config c;
    c.periods.push_back({0x100, 10ms, 20});
    // one 29-bit 0x100 early on; the 11-bit 0x100 runs to the end of the log
    auto run = run_rules("(1.000000) can0 100#00\n(1.001000) can0 00000100#00\n"
                         "(1.010000) can0 100#00\n(1.020000) can0 100#00\n",
                         c);
    CHECK(count_findings(run.findings(), Severity::Warning, "can-period", "0x00000100 stopped") ==
          1);
    CHECK(count_findings(run.findings(), Severity::Warning, "can-period", "0x100 stopped") == 0);
}

TEST_CASE("period: a gap of almost two periods is about one frame missing") {
    Config c;
    c.periods.push_back({0x100, 10ms, 20});
    auto run = run_rules("(1.000000) can0 100#00\n(1.019900) can0 100#00\n", c);
    CHECK(count_findings(run.findings(), Severity::Warning, "can-period", "about 1 frames") == 1);
}

TEST_CASE("period: a late frame that implies no missing frame does not claim one") {
    Config c;
    c.periods.push_back({0x100, 10ms, 20});
    auto run = run_rules("(1.000000) can0 100#00\n(1.014000) can0 100#00\n", c);
    CHECK(count_findings(run.findings(), Severity::Warning, "can-period", "late: 14.000 ms") == 1);
    CHECK(count_findings(run.findings(), Severity::Warning, "can-period", "missing") == 0);
}

TEST_CASE("bus-off: a Linux restarted frame ends the bus-off") {
    auto run = run_rules("(1.000000) can0 20000040#0000000000000000\n"
                         "(1.100000) can0 20000100#0000000000000000\n"
                         "(1.200000) can0 100#00\n");
    CHECK(count_findings(run.findings(), Severity::Error, "can-bus-off", "still bus-off") == 0);
    CHECK(count_findings(run.findings(), Severity::Info, "can-bus-off", "restarted") == 1);
}

TEST_CASE("config: an I2C speed limit that is not a number is refused") {
    Config c;
    c.i2c_max_khz = std::numeric_limits<double>::quiet_NaN();
    CHECK_FALSE(c.validate().empty());
    c.i2c_max_khz = std::numeric_limits<double>::infinity();
    CHECK_FALSE(c.validate().empty());
}
