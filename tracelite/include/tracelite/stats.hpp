// Counting and timing statistics, collected while the rules run. The StatsRule is a Rule like
// the others (so the Checker feeds it), but its result is a table, not findings.
#ifndef TRACELITE_STATS_HPP
#define TRACELITE_STATS_HPP

#include <cmath>
#include <cstdint>
#include <map>
#include <optional>
#include <string_view>

#include "tracelite/events.hpp"
#include "tracelite/finding.hpp"
#include "tracelite/rules.hpp"

namespace tl {

// Running mean and spread without keeping the samples (Welford's method).
class RunningStats {
  public:
    void add(double x) noexcept {
        ++count_;
        const double delta = x - mean_;
        mean_ += delta / static_cast<double>(count_);
        m2_ += delta * (x - mean_);
        min_ = count_ == 1 ? x : (x < min_ ? x : min_);
        max_ = count_ == 1 ? x : (x > max_ ? x : max_);
    }
    [[nodiscard]] std::uint64_t count() const noexcept {
        return count_;
    }
    [[nodiscard]] double mean() const noexcept {
        return mean_;
    }
    [[nodiscard]] double min() const noexcept {
        return min_;
    }
    [[nodiscard]] double max() const noexcept {
        return max_;
    }
    // sample standard deviation; 0 with fewer than two samples
    [[nodiscard]] double stddev() const noexcept {
        return count_ < 2 ? 0.0 : std::sqrt(m2_ / static_cast<double>(count_ - 1));
    }

  private:
    std::uint64_t count_{0};
    double mean_{0.0};
    double m2_{0.0};
    double min_{0.0};
    double max_{0.0};
};

struct CanIdKey {
    Name iface;
    std::uint32_t id{0};
    bool extended{false};
    auto operator<=>(const CanIdKey &) const = default;
};

struct CanIdStats {
    std::uint64_t frames{0};
    Timestamp first{};
    Timestamp last{};
    RunningStats gap_us; // time between consecutive frames of this id
    std::uint8_t min_len{255};
    std::uint8_t max_len{0};
    bool fd{false};
};

struct I2cAddressStats {
    std::uint64_t transactions{0};
    std::uint64_t nacked{0};
    std::uint64_t bytes_written{0};
    std::uint64_t bytes_read{0};
};

class StatsRule {
  public:
    static constexpr std::string_view name = "stats";
    explicit StatsRule(const Config &) {
    }
    void on_event(const Event &event, FindingSink &sink);
    // cppcheck-suppress functionStatic
    void finish(FindingSink &) {
    }

    [[nodiscard]] const std::map<CanIdKey, CanIdStats> &can_ids() const noexcept {
        return can_ids_;
    }
    [[nodiscard]] const std::map<std::uint8_t, I2cAddressStats> &i2c_addresses() const noexcept {
        return i2c_addresses_;
    }
    [[nodiscard]] std::uint64_t can_frames() const noexcept {
        return can_frames_;
    }
    [[nodiscard]] std::uint64_t error_frames() const noexcept {
        return error_frames_;
    }
    [[nodiscard]] std::uint64_t state_notes() const noexcept {
        return state_notes_;
    }
    [[nodiscard]] std::uint64_t i2c_events() const noexcept {
        return i2c_events_;
    }
    [[nodiscard]] Timestamp first_time() const noexcept {
        return first_;
    }
    [[nodiscard]] Timestamp last_time() const noexcept {
        return last_;
    }

  private:
    std::map<CanIdKey, CanIdStats> can_ids_;
    std::map<std::uint8_t, I2cAddressStats> i2c_addresses_;
    std::uint64_t can_frames_{0};
    std::uint64_t error_frames_{0};
    std::uint64_t state_notes_{0};
    std::uint64_t i2c_events_{0};
    Timestamp first_{};
    Timestamp last_{};
    bool any_{false};
    // I2C transaction in progress on each bus, per the last ADDR seen there. The table itself
    // is by address, over all buses.
    struct Transaction {
        std::optional<std::uint8_t> addr;
        bool read{false};
    };
    std::map<Name, Transaction> current_;
};

} // namespace tl

#endif
