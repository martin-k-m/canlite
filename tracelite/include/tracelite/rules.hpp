// The checks. Each rule is a small class that sees every event once, in order, and
// reports findings. A rule only has to satisfy the Rule concept: no base class, no
// virtual calls. The Checker (checker.hpp) holds a list of rules as a std::tuple.
#ifndef TRACELITE_RULES_HPP
#define TRACELITE_RULES_HPP

#include <chrono>
#include <concepts>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "tracelite/events.hpp"
#include "tracelite/finding.hpp"
#include "tracelite/ring_buffer.hpp"

namespace tl {

template <typename R>
concept Rule = requires(R rule, const Event &event, FindingSink &sink) {
    { R::name } -> std::convertible_to<std::string_view>;
    { rule.on_event(event, sink) } -> std::same_as<void>;
    { rule.finish(sink) } -> std::same_as<void>;
};

// ---- settings --------------------------------------------------------------

// "id 0x100 may appear at most max_count times in any window"
struct RateLimit {
    std::uint32_t id{0};
    std::uint32_t max_count{0}; // 1 to RateLimit::kMaxCount
    Timestamp window{};
    static constexpr std::uint32_t kMaxCount = 255;
};

// "id 0x100 should arrive every `period`, give or take tolerance_percent"
struct PeriodSpec {
    std::uint32_t id{0};
    Timestamp period{};
    std::uint32_t tolerance_percent{20};
};

struct Config {
    std::vector<RateLimit> rates;
    std::vector<PeriodSpec> periods;
    // error storm: this many error frames inside this window
    std::uint32_t storm_count{10}; // 2 to 63
    Timestamp storm_window{std::chrono::milliseconds(5)};
    // I2C: bytes closer together than 9 clock periods of this speed are reported
    double i2c_max_khz{400.0};
    // I2C: a byte this many times slower than the typical byte suggests clock stretching
    double stretch_factor{1.5};

    // Empty string if the settings make sense, else a sentence saying what is wrong.
    [[nodiscard]] std::string validate() const;
};

// ---- rules -----------------------------------------------------------------

// Time stamps should not go backwards (per source). A log that does is broken, or was merged
// from two clocks, and every other rule's timing result is suspect.
class TimeOrderRule {
  public:
    static constexpr std::string_view name = "time-order";
    explicit TimeOrderRule(const Config &) {
    }
    void on_event(const Event &event, FindingSink &sink);
    // cppcheck-suppress functionStatic
    void finish(FindingSink &) {
    }

  private:
    std::map<Name, Timestamp> last_;
    std::size_t reported_{0};
};

// One id is one stream per interface and frame format: 0x100 on can0, 0x100 on can1 and the
// 29-bit 0x100 are different messages, so the rate and period rules count them apart.
struct Stream {
    Name iface;
    bool extended{false};
    auto operator<=>(const Stream &) const = default;
};

// A CAN id appeared too often inside a sliding window.
class CanRateRule {
  public:
    static constexpr std::string_view name = "can-rate";
    explicit CanRateRule(const Config &config);
    void on_event(const Event &event, FindingSink &sink);
    // cppcheck-suppress functionStatic
    void finish(FindingSink &) {
    }

  private:
    struct Seen {
        RingBuffer<Timestamp, RateLimit::kMaxCount + 1> times;
        bool over{false};
    };
    struct State {
        RateLimit limit;
        std::map<Stream, Seen> streams;
    };
    std::vector<State> states_;
};

// A CAN id that should be periodic arrived late, early, or stopped.
class CanPeriodRule {
  public:
    static constexpr std::string_view name = "can-period";
    explicit CanPeriodRule(const Config &config);
    void on_event(const Event &event, FindingSink &sink);
    void finish(FindingSink &sink);

  private:
    struct State {
        PeriodSpec spec;
        std::map<Stream, Timestamp> last;
    };
    std::vector<State> states_;
    Timestamp log_end_{};
    bool any_event_{false};
};

// Error frames, error-passive, bus-off, error storms.
class BusOffRule {
  public:
    static constexpr std::string_view name = "can-bus-off";
    explicit BusOffRule(Config config);
    void on_event(const Event &event, FindingSink &sink);
    void finish(FindingSink &sink);

  private:
    struct Iface {
        std::optional<Timestamp> bus_off_since;
        std::optional<Timestamp> bus_off_reported;
        RingBuffer<Timestamp, 64> error_times;
        bool in_storm{false};
    };
    Config config_;
    std::map<Name, Iface> ifaces_;
    std::uint64_t error_frames_{0};
    std::uint64_t ack_errors_{0};
    std::uint64_t protocol_errors_{0};
    std::uint64_t other_errors_{0};
    Timestamp last_error_{};
    bool first_ack_reported_{false};
    bool first_error_reported_{false};
};

// Two nodes using one CAN id, which a log cannot show directly. It only judges ids that look
// periodic (steady gaps), and then reports a change of length or format, or many frames far too
// early for the usual period. A heuristic: it says "suspected", never "proved".
class DuplicateIdRule {
  public:
    static constexpr std::string_view name = "can-duplicate-id";
    explicit DuplicateIdRule(const Config &) {
    }
    void on_event(const Event &event, FindingSink &sink);
    void finish(FindingSink &sink);

  private:
    struct Key {
        Name iface;
        std::uint32_t id{0};
        bool extended{false};
        auto operator<=>(const Key &) const = default;
    };
    struct State {
        std::optional<Timestamp> last;
        RingBuffer<std::int64_t, 16> gaps; // microseconds
        std::int64_t learned_period{0};    // 0 until learned
        std::uint64_t early_total{0};
        std::uint64_t frames_since_learned{0};
        std::uint64_t frames{0};
        std::uint8_t learned_len{0};
        bool learned_fd{false};
        bool format_reported{false};
        bool early_reported{false};
    };
    std::map<Key, State> states_;
};

// I2C: a device did not answer, refused a byte, or the master did something odd with ACKs.
class I2cAckRule {
  public:
    static constexpr std::string_view name = "i2c-ack";
    explicit I2cAckRule(const Config &) {
    }
    void on_event(const Event &event, FindingSink &sink);
    void finish(FindingSink &sink);

  private:
    struct Bus {
        std::uint8_t addr{0};
        bool read{false};
        bool addressed{false};
        bool nack_seen{false}; // the last byte of a read was NACKed
        bool last_read_acked{false};
        std::size_t byte_index{0};
        Timestamp last_t{};
    };
    std::map<Name, Bus> buses_;
    std::uint64_t nack_addr_{0};
    std::uint64_t nack_data_{0};
};

// I2C: START, address, data and STOP must come in a legal order.
class I2cProtocolRule {
  public:
    static constexpr std::string_view name = "i2c-protocol";
    explicit I2cProtocolRule(const Config &) {
    }
    void on_event(const Event &event, FindingSink &sink);
    void finish(FindingSink &sink);

  private:
    enum class State : std::uint8_t { Idle, Started, InTransaction };
    struct Bus {
        State state{State::Idle};
        Timestamp last_t{};
    };
    std::map<Name, Bus> buses_;
};

// I2C: how fast are the bytes, and does the clock seem to stretch? Works from the time
// between the end of one byte and the end of the next, which is nine clock periods.
class I2cTimingRule {
  public:
    static constexpr std::string_view name = "i2c-timing";
    explicit I2cTimingRule(Config config) : config_(std::move(config)) {
    }
    void on_event(const Event &event, FindingSink &sink);
    void finish(FindingSink &sink);

  private:
    struct Bus {
        std::optional<Timestamp> prev_byte;  // end of the previous byte in this transaction
        RingBuffer<std::int64_t, 32> recent; // recent byte times in microseconds
        bool fast_reported{false};
        bool stretch_reported{false};
        std::uint64_t fast_total{0};
        std::uint64_t stretch_total{0};
    };
    Config config_;
    std::map<Name, Bus> buses_;
};

} // namespace tl

#endif
