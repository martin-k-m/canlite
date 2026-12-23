// What the rules report.
#ifndef TRACELITE_FINDING_HPP
#define TRACELITE_FINDING_HPP

#include <algorithm>
#include <ranges>
#include <array>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "tracelite/events.hpp"

namespace tl {

enum class Severity : std::uint8_t { Info = 0, Warning = 1, Error = 2, Critical = 3 };

[[nodiscard]] std::string_view to_string(Severity severity) noexcept;

struct Finding {
    Severity severity{Severity::Info};
    Timestamp t{};
    std::string rule;
    std::string message;
};

// Where rules put their findings.
class FindingSink {
  public:
    void add(Severity severity, Timestamp t, std::string_view rule, std::string message) {
        ++counts_[static_cast<std::size_t>(severity)];
        findings_.push_back(Finding{severity, t, std::string(rule), std::move(message)});
    }

    [[nodiscard]] const std::vector<Finding> &all() const noexcept {
        return findings_;
    }
    [[nodiscard]] std::size_t count(Severity severity) const noexcept {
        return counts_[static_cast<std::size_t>(severity)];
    }
    [[nodiscard]] std::size_t count_at_least(Severity severity) const noexcept {
        std::size_t n = 0;
        for (auto s = static_cast<std::size_t>(severity); s < counts_.size(); ++s) {
            n += counts_[s];
        }
        return n;
    }

    // Rules see events one at a time and some report late (at the end), so the list is
    // sorted by time at the end. Stable: findings with the same time keep their order.
    void sort_by_time() {
        std::ranges::stable_sort(findings_,
                                 [](const Finding &a, const Finding &b) { return a.t < b.t; });
    }

  private:
    std::vector<Finding> findings_;
    std::array<std::size_t, 4> counts_{};
};

} // namespace tl

#endif
