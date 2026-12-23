// A small benchmark with no dependencies. It measures three things on synthetic logs made in
// memory:
//   parse        how fast text lines become typed events
//   check        parse plus every rule (the default checker)
//   window       a sliding time window kept in tl::RingBuffer versus std::deque
// Numbers depend on the machine and the build; run it yourself and read the header it prints.
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <deque>
#include <format>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#include "tracelite/checker.hpp"
#include "tracelite/parse.hpp"
#include "tracelite/ring_buffer.hpp"

namespace {

using Clock = std::chrono::steady_clock;

std::uint64_t g_sink = 0; // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)
// g_sink keeps the optimiser from deleting the work

struct Rng { // xorshift64: small and the same everywhere
    std::uint64_t s{88172645463325252ULL};
    std::uint64_t next() {
        s ^= s << 13;
        s ^= s >> 7;
        s ^= s << 17;
        return s;
    }
};

// 20 periodic ids, 1 to 8 data bytes, 1% error frames, plus some I2C traffic if asked
std::string make_log(std::size_t lines, bool with_i2c) {
    std::string text;
    text.reserve(lines * 40);
    Rng rng;
    std::int64_t t = 0;
    for (std::size_t i = 0; i < lines; ++i) {
        t += 50 + static_cast<std::int64_t>(rng.next() % 200);
        const std::uint64_t r = rng.next();
        if (with_i2c && r % 10 == 0) {
            text +=
                std::format("{}.{:06} i2c0 DATA {:02X} ACK\n", t / 1000000, t % 1000000, r >> 56);
        } else if (r % 100 == 1) {
            text += std::format("({}.{:06}) can0 20000088#0000000000000000\n", t / 1000000,
                                t % 1000000);
        } else {
            const std::uint32_t id = 0x100U + static_cast<std::uint32_t>((r >> 8) % 20U) * 0x10U;
            const std::size_t len = 1 + ((r >> 20) % 8);
            text += std::format("({}.{:06}) can0 {:03X}#", t / 1000000, t % 1000000, id);
            for (std::size_t k = 0; k < len; ++k) {
                text += std::format("{:02X}", (r >> (k * 7)) & 0xFFU);
            }
            text += '\n';
        }
    }
    if (with_i2c) { // a legal transaction around the data bytes keeps the protocol rule quiet-ish
        text += "0.000001 i2c0 START\n";
    }
    return text;
}

template <typename F> double best_seconds(int repeats, F work) {
    double best = 1e30;
    for (int i = 0; i < repeats; ++i) {
        const auto start = Clock::now();
        work();
        const std::chrono::duration<double> d = Clock::now() - start;
        best = std::min(best, d.count());
    }
    return best;
}

void row(const std::string &name, double seconds, double items, double bytes) {
    const std::string rate = bytes > 0.0 ? std::format("{:.1f} MB/s", bytes / seconds / 1e6) : "-";
    std::cout << std::format("  {:<34} {:>9.3f} s  {:>8.2f} M items/s  {:>12}\n", name, seconds,
                             items / seconds / 1e6, rate);
}

std::string cpu_name() {
    std::ifstream f("/proc/cpuinfo");
    std::string line;
    while (std::getline(f, line)) {
        if (line.starts_with("model name")) {
            const auto colon = line.find(':');
            return colon == std::string::npos ? line : line.substr(colon + 2);
        }
    }
    return "unknown CPU";
}

} // namespace

int main(int argc, char **argv) { // NOLINT(bugprone-exception-escape)
    std::size_t lines = 1'000'000;
    if (argc > 1) {
        lines = static_cast<std::size_t>(std::stoull(argv[1]));
    }
    std::cout << "tracelite benchmark\n";
    std::cout << "  cpu: " << cpu_name() << "\n";
#if defined(__clang__)
    std::cout << "  compiler: clang " << __clang_version__ << "\n";
#elif defined(__GNUC__)
    std::cout << "  compiler: gcc " << __VERSION__ << "\n";
#endif
#ifdef NDEBUG
    std::cout << "  build: optimised (NDEBUG)\n";
#else
    std::cout << "  build: NOT optimised, numbers are not meaningful\n";
#endif
    std::cout << std::format("  input: {} lines, best of 5 runs\n\n", lines);

    const std::string can_log = make_log(lines, false);
    const std::string mixed_log = make_log(lines, true);
    const auto can_bytes = static_cast<double>(can_log.size());
    const auto mixed_bytes = static_cast<double>(mixed_log.size());

    {
        std::uint64_t events = 0;
        const double s = best_seconds(5, [&] {
            events = 0;
            const tl::ParseSummary p =
                tl::parse_text(can_log, [&](const tl::Event &) { ++events; });
            g_sink += p.events;
        });
        row("parse (CAN lines)", s, static_cast<double>(lines), can_bytes);
    }
    {
        const double s = best_seconds(5, [&] {
            const tl::ParseSummary p = tl::parse_text(mixed_log, [&](const tl::Event &) {});
            g_sink += p.events;
        });
        row("parse (CAN and I2C lines)", s, static_cast<double>(lines), mixed_bytes);
    }
    {
        tl::Config config;
        config.rates.push_back({0x100, 255, std::chrono::milliseconds(1)});
        config.periods.push_back({0x110, std::chrono::milliseconds(1), 50});
        const double s = best_seconds(5, [&] {
            tl::DefaultChecker checker(config);
            const tl::ParseSummary p =
                tl::parse_text(can_log, [&](const tl::Event &e) { checker.feed(e); });
            checker.finish();
            g_sink += p.events + checker.findings().all().size();
        });
        row("parse + all rules (CAN lines)", s, static_cast<double>(lines), can_bytes);
    }

    // ---- sliding window: RingBuffer against std::deque --------------------------
    constexpr std::size_t kWindowOps = 20'000'000;
    constexpr std::int64_t kWindowUs = 2000; // about 16 events at a 125 us step
    {
        const double s = best_seconds(5, [&] {
            tl::RingBuffer<std::int64_t, 256> window;
            std::int64_t t = 0;
            std::uint64_t in_window = 0;
            for (std::size_t i = 0; i < kWindowOps; ++i) {
                t += 125;
                window.push(t);
                while (!window.empty() && window.front() < t - kWindowUs) {
                    window.pop_front();
                }
                in_window += window.size();
            }
            g_sink += in_window;
        });
        row("sliding window: RingBuffer", s, static_cast<double>(kWindowOps), 0.0);
    }
    {
        const double s = best_seconds(5, [&] {
            std::deque<std::int64_t> window;
            std::int64_t t = 0;
            std::uint64_t in_window = 0;
            for (std::size_t i = 0; i < kWindowOps; ++i) {
                t += 125;
                window.push_back(t);
                while (!window.empty() && window.front() < t - kWindowUs) {
                    window.pop_front();
                }
                in_window += window.size();
            }
            g_sink += in_window;
        });
        row("sliding window: std::deque", s, static_cast<double>(kWindowOps), 0.0);
    }
    std::cout << "\n  (checksum " << g_sink
              << ", printed only so the work cannot be optimised away)\n";
    return 0;
}
