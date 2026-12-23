// From the bytes of a frame to signal values, and the two things worth reporting about them:
// a value outside its [min|max], and a frame shorter than the DBC says.
#ifndef TRACELITE_DECODE_HPP
#define TRACELITE_DECODE_HPP

#include <cstddef>
#include <cstdint>
#include <map>
#include <span>
#include <string_view>
#include <tuple>
#include <vector>

#include "tracelite/dbc.hpp"
#include "tracelite/events.hpp"
#include "tracelite/finding.hpp"

namespace tl {

// How many data bytes a frame needs for the whole signal to be there.
[[nodiscard]] std::size_t bytes_needed(const Signal &signal) noexcept;

// The signal's bits as a number, sign extended to 64 bits if the signal is signed.
// `data` must hold at least bytes_needed(signal) bytes.
[[nodiscard]] std::uint64_t extract_raw(std::span<const std::uint8_t> data,
                                        const Signal &signal) noexcept;

// raw * factor + offset, in double precision.
[[nodiscard]] double physical_value(std::uint64_t raw, const Signal &signal) noexcept;

// Outside [min|max]. Never true for a signal with no range.
[[nodiscard]] bool out_of_range(double value, const Signal &signal) noexcept;

// One decoded signal. The pointers point into the Dbc.
struct Reading {
    const Message *message{nullptr};
    const Signal *signal{nullptr};
    std::uint64_t raw{0};
    double value{0.0};
    bool outside{false};
};

class SignalDecoder {
  public:
    static constexpr std::string_view kRangeRule = "can-signal-range";
    static constexpr std::string_view kLengthRule = "can-signal-length";

    explicit SignalDecoder(const Dbc &dbc) : dbc_(&dbc) {
    }

    // Decode one frame. The list is empty for a remote frame or an id that is not in the DBC.
    // It is reused by the next call.
    const std::vector<Reading> &decode(const CanFrame &frame, FindingSink &sink);

    // Call once after the last frame: reports how often each problem happened.
    void finish(FindingSink &sink);

    [[nodiscard]] std::uint64_t frames_decoded() const noexcept {
        return frames_decoded_;
    }
    [[nodiscard]] std::uint64_t frames_unknown() const noexcept {
        return frames_unknown_;
    }
    [[nodiscard]] std::uint64_t values() const noexcept {
        return values_;
    }
    [[nodiscard]] std::uint64_t values_outside() const noexcept {
        return values_outside_;
    }

  private:
    // One signal on one interface: (interface, id, extended, position of the signal)
    using SignalKey = std::tuple<Name, std::uint32_t, bool, std::size_t>;
    struct RangeState {
        const Message *message{nullptr};
        const Signal *signal{nullptr};
        bool outside{false}; // was the last value outside?
        std::uint64_t total{0};
        std::uint64_t outside_total{0};
        Timestamp last_outside{};
    };
    struct ShortState {
        const Message *message{nullptr};
        std::uint64_t total{0};
        Timestamp last{};
    };

    const Dbc *dbc_; // not owned
    std::vector<Reading> readings_;
    std::map<SignalKey, RangeState> ranges_;
    std::map<std::tuple<Name, std::uint32_t, bool>, ShortState> short_frames_;
    std::uint64_t frames_decoded_{0};
    std::uint64_t frames_unknown_{0};
    std::uint64_t values_{0};
    std::uint64_t values_outside_{0};
};

} // namespace tl

#endif
