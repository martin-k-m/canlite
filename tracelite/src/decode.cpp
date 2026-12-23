#include "tracelite/decode.hpp"

#include <cmath>
#include <format>
#include <string>

namespace tl {

namespace {

// The place of the signal's last (least significant) Motorola bit when the bits are counted in
// the order they are sent: byte 0 bit 7 is 0, byte 0 bit 0 is 7, byte 1 bit 7 is 8, and so on.
std::size_t last_sent_position(const Signal &s) noexcept {
    const std::size_t first = 8 * (s.start / 8) + (7 - s.start % 8);
    return first + s.length - 1;
}

std::string range_text(const Signal &s) {
    return std::format("[{:.15g}|{:.15g}]", s.minimum, s.maximum);
}

std::string value_text(const Message &m, const Signal &s, double value) {
    return std::format("{}.{} = {:.15g}{}{}", m.name, s.name, value, s.unit.empty() ? "" : " ",
                       s.unit);
}

} // namespace

std::size_t bytes_needed(const Signal &s) noexcept {
    // Intel: the start bit is the least significant bit and the signal counts upwards from it.
    const std::size_t last = s.big_endian ? last_sent_position(s) : s.start + s.length - 1;
    return last / 8 + 1;
}

std::uint64_t extract_raw(std::span<const std::uint8_t> data, const Signal &s) noexcept {
    const auto bit = [&](std::size_t n) {
        return std::uint64_t{(static_cast<unsigned>(data[n / 8]) >> (n % 8)) & 1U};
    };
    std::uint64_t raw = 0;
    if (s.big_endian) {
        // Motorola: the start bit is the MOST significant bit. Go down through the byte; after
        // bit 0 continue at bit 7 of the next byte, which is 15 bit numbers higher.
        std::size_t n = s.start;
        for (std::size_t i = 0; i < s.length; ++i) {
            raw = (raw << 1U) | bit(n);
            n = (n % 8 == 0) ? n + 15 : n - 1;
        }
    } else {
        // Intel: the start bit is the least significant bit, and bit numbers just go up.
        for (std::size_t i = 0; i < s.length; ++i) {
            raw |= bit(s.start + i) << i;
        }
    }
    // Two's complement: if the top bit of the signal is set, copy it into all the higher bits.
    if (s.is_signed && s.length > 0 && s.length < 64 && ((raw >> (s.length - 1)) & 1U) != 0U) {
        raw |= ~std::uint64_t{0} << s.length;
    }
    return raw;
}

double physical_value(std::uint64_t raw, const Signal &s) noexcept {
    const double number = s.is_signed ? static_cast<double>(static_cast<std::int64_t>(raw))
                                      : static_cast<double>(raw);
    return number * s.factor + s.offset;
}

bool out_of_range(double value, const Signal &s) noexcept {
    if (!s.has_range()) {
        return false;
    }
    // Values move in steps of |factor|, and floating point is not exact: 3 * 0.1 is
    // 0.30000000000000004. So a value must pass a limit by more than 1/1000 of a step.
    const double slack = std::abs(s.factor) / 1000.0;
    return value < s.minimum - slack || value > s.maximum + slack;
}

const std::vector<Reading> &SignalDecoder::decode(const CanFrame &frame, FindingSink &sink) {
    readings_.clear();
    if (frame.remote) {
        return readings_; // a remote frame asks for data and carries none
    }
    const Message *message = dbc_->find(frame.id, frame.extended);
    if (message == nullptr) {
        ++frames_unknown_;
        return readings_;
    }
    ++frames_decoded_;
    const std::span<const std::uint8_t> data(frame.data.data(), frame.len);
    std::size_t missing = 0;
    for (std::size_t i = 0; i < message->signals.size(); ++i) {
        const Signal &signal = message->signals[i];
        if (bytes_needed(signal) > data.size()) {
            ++missing;
            continue;
        }
        Reading r;
        r.message = message;
        r.signal = &signal;
        r.raw = extract_raw(data, signal);
        r.value = physical_value(r.raw, signal);
        r.outside = out_of_range(r.value, signal);
        readings_.push_back(r);
        ++values_;

        if (!signal.has_range()) {
            continue;
        }
        RangeState &state = ranges_[{frame.iface, frame.id, frame.extended, i}];
        state.message = message;
        state.signal = &signal;
        ++state.total;
        if (r.outside) {
            ++values_outside_;
            ++state.outside_total;
            state.last_outside = frame.t;
            // Report when the value leaves the range, not again for every frame it stays out.
            if (!state.outside) {
                sink.add(Severity::Error, frame.t, kRangeRule,
                         std::format("{} is outside {} on {}",
                                     value_text(*message, signal, r.value), range_text(signal),
                                     frame.iface.view()));
            }
        }
        state.outside = r.outside;
    }

    if (data.size() < message->size) {
        ShortState &state = short_frames_[{frame.iface, frame.id, frame.extended}];
        state.message = message;
        state.last = frame.t;
        if (++state.total == 1) {
            sink.add(Severity::Warning, frame.t, kLengthRule,
                     std::format("{} has {} data bytes on {}, the DBC says {}: {} of its {} "
                                 "signals cannot be decoded",
                                 message->name, data.size(), frame.iface.view(), message->size,
                                 missing, message->signals.size()));
        }
    }
    return readings_;
}

void SignalDecoder::finish(FindingSink &sink) {
    for (const auto &[key, state] : ranges_) {
        if (state.outside_total > 1) {
            sink.add(Severity::Info, state.last_outside, kRangeRule,
                     std::format("{}.{} on {}: {} of {} values were outside {}",
                                 state.message->name, state.signal->name, std::get<0>(key).view(),
                                 state.outside_total, state.total, range_text(*state.signal)));
        }
    }
    for (const auto &[key, state] : short_frames_) {
        if (state.total > 1) {
            sink.add(Severity::Info, state.last, kLengthRule,
                     std::format("{} on {}: {} frames in total were shorter than the DBC says",
                                 state.message->name, std::get<0>(key).view(), state.total));
        }
    }
}

} // namespace tl
