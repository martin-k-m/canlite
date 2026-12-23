// Runs a list of rules over a stream of events.
//
// The list is a template parameter pack, so the compiler knows every rule type: there is no
// virtual call and no allocation per event. Adding a rule is one line in the type list.
#ifndef TRACELITE_CHECKER_HPP
#define TRACELITE_CHECKER_HPP

#include <tuple>

#include "tracelite/events.hpp"
#include "tracelite/finding.hpp"
#include "tracelite/rules.hpp"
#include "tracelite/stats.hpp"

namespace tl {

template <typename R>
concept ConfigurableRule = Rule<R> && std::constructible_from<R, const Config &>;

template <ConfigurableRule... Rs> class Checker {
  public:
    explicit Checker(const Config &config) : rules_(Rs(config)...) {
    }

    void feed(const Event &event) {
        std::apply([&](auto &...rule) { (rule.on_event(event, sink_), ...); }, rules_);
    }

    // Call once after the last event. Rules that report at the end do it here; then the findings
    // are sorted by time.
    void finish() {
        std::apply([&](auto &...rule) { (rule.finish(sink_), ...); }, rules_);
        sink_.sort_by_time();
    }

    [[nodiscard]] const FindingSink &findings() const noexcept {
        return sink_;
    }

    template <typename R> [[nodiscard]] const R &rule() const noexcept {
        return std::get<R>(rules_);
    }

  private:
    std::tuple<Rs...> rules_;
    FindingSink sink_;
};

using DefaultChecker =
    Checker<TimeOrderRule, CanRateRule, CanPeriodRule, BusOffRule, DuplicateIdRule, I2cAckRule,
            I2cProtocolRule, I2cTimingRule, StatsRule>;

} // namespace tl

#endif
