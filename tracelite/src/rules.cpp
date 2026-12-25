#include "tracelite/rules.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <ranges>
#include <string>

namespace tl {

namespace {

// Small formatting helpers, on top of std::format.
std::string ms(Timestamp t) {
    const auto us = t.count();
    return std::format("{}.{:03} ms", us / 1000, (us < 0 ? -us : us) % 1000);
}

std::string id_text(std::uint32_t id, bool extended) {
    return extended ? std::format("0x{:08X}", id) : std::format("0x{:03X}", id);
}

std::string_view rw(bool read) {
    return read ? "R" : "W";
}

// The middle value of the first `count` items of a ring (a copy is sorted, the ring is untouched).
template <std::size_t N> std::int64_t median_of(const RingBuffer<std::int64_t, N> &values) {
    std::array<std::int64_t, N> tmp{};
    const std::size_t count = values.size();
    for (std::size_t i = 0; i < count; ++i) {
        tmp[i] = values[i];
    }
    std::sort(tmp.begin(), tmp.begin() + static_cast<std::ptrdiff_t>(count));
    return tmp[count / 2];
}

} // namespace

std::string_view to_string(Severity severity) noexcept {
    switch (severity) {
    case Severity::Info:
        return "info";
    case Severity::Warning:
        return "warning";
    case Severity::Error:
        return "error";
    case Severity::Critical:
        return "critical";
    }
    return "unknown";
}

std::string Config::validate() const {
    for (const RateLimit &r : rates) {
        if (r.max_count == 0 || r.max_count > RateLimit::kMaxCount) {
            return std::format("rate limit count must be 1 to {}", RateLimit::kMaxCount);
        }
        if (r.window.count() <= 0) {
            return "rate limit window must be positive";
        }
    }
    for (const PeriodSpec &p : periods) {
        if (p.period.count() <= 0) {
            return "period must be positive";
        }
        if (p.tolerance_percent > 100) {
            return "period tolerance must be 0 to 100 percent";
        }
    }
    if (storm_count < 2 || storm_count > 63) {
        return "error storm count must be 2 to 63";
    }
    if (storm_window.count() <= 0) {
        return "error storm window must be positive";
    }
    if (!std::isfinite(i2c_max_khz) || i2c_max_khz <= 0.0) {
        return "I2C speed limit must be positive";
    }
    if (stretch_factor <= 1.0) {
        return "stretch factor must be above 1";
    }
    return {};
}

// ---- TimeOrderRule -------------------------------------------------------------

void TimeOrderRule::on_event(const Event &event, FindingSink &sink) {
    const Timestamp t = time_of(event);
    const Name source = std::visit(
        [](const auto &e) {
            if constexpr (requires { e.iface; }) {
                return e.iface;
            } else {
                return e.bus;
            }
        },
        event);
    const auto it = last_.find(source);
    if (it != last_.end() && t < it->second) {
        constexpr std::size_t kMaxReports = 5; // a broken clock would flood the report
        if (reported_ < kMaxReports) {
            sink.add(Severity::Warning, t, name,
                     std::format("time goes backwards on {}: {} us after {} us", source.view(),
                                 t.count(), it->second.count()));
        }
        ++reported_;
    }
    last_[source] = (it == last_.end() || t > it->second) ? t : it->second;
}

// ---- CanRateRule ---------------------------------------------------------------

CanRateRule::CanRateRule(const Config &config) {
    for (const RateLimit &limit : config.rates) {
        states_.push_back(State{limit, {}});
    }
}

void CanRateRule::on_event(const Event &event, FindingSink &sink) {
    const auto *frame = std::get_if<CanFrame>(&event);
    if (frame == nullptr) {
        return;
    }
    for (State &s : states_) {
        if (s.limit.id != frame->id) {
            continue;
        }
        Seen &seen = s.streams[Stream{frame->iface, frame->extended}];
        seen.times.push(frame->t);
        // max_count + 1 frames inside the window is one too many.
        const bool enough = seen.times.size() > s.limit.max_count;
        const Timestamp span =
            enough ? frame->t - seen.times[seen.times.size() - 1 - s.limit.max_count] : Timestamp{};
        const bool too_many = enough && span <= s.limit.window;
        if (too_many && !seen.over) {
            sink.add(Severity::Warning, frame->t, name,
                     std::format("id {}: {} frames within {} (limit {} per {}) on {}",
                                 id_text(frame->id, frame->extended), s.limit.max_count + 1U,
                                 ms(span), s.limit.max_count, ms(s.limit.window),
                                 frame->iface.view()));
        }
        seen.over = too_many;
    }
}

// ---- CanPeriodRule -------------------------------------------------------------

CanPeriodRule::CanPeriodRule(const Config &config) {
    for (const PeriodSpec &spec : config.periods) {
        states_.push_back(State{spec, {}});
    }
}

void CanPeriodRule::on_event(const Event &event, FindingSink &sink) {
    const Timestamp t = time_of(event);
    if (!any_event_ || t > log_end_) {
        log_end_ = t;
    }
    any_event_ = true;
    const auto *frame = std::get_if<CanFrame>(&event);
    if (frame == nullptr) {
        return;
    }
    for (State &s : states_) {
        if (s.spec.id != frame->id) {
            continue;
        }
        const Stream stream{frame->iface, frame->extended};
        if (const auto last = s.last.find(stream); last != s.last.end()) {
            const std::int64_t gap = (frame->t - last->second).count();
            const std::int64_t period = s.spec.period.count();
            const std::int64_t tol =
                period * static_cast<std::int64_t>(s.spec.tolerance_percent) / 100;
            if (gap > period + tol) {
                // Under 1.5 periods the gap is late but no frame is missing from it.
                const std::int64_t missing = (gap + period / 2) / period - 1;
                const std::string note =
                    missing > 0 ? std::format(" (about {} frames missing)", missing) : "";
                sink.add(Severity::Warning, frame->t, name,
                         std::format("id {} late: {} since the last frame, "
                                     "expected {} +/- {}%{} on {}",
                                     id_text(frame->id, frame->extended), ms(Timestamp(gap)),
                                     ms(s.spec.period), s.spec.tolerance_percent,
                                     note, frame->iface.view()));
            } else if (gap < period - tol) {
                sink.add(
                    Severity::Warning, frame->t, name,
                    std::format("id {} early: {} since the last frame, expected {} +/- {}% on {}",
                                id_text(frame->id, frame->extended), ms(Timestamp(gap)),
                                ms(s.spec.period), s.spec.tolerance_percent, frame->iface.view()));
            }
        }
        s.last[stream] = frame->t;
    }
}

void CanPeriodRule::finish(FindingSink &sink) {
    for (const State &s : states_) {
        const std::string id = id_text(s.spec.id, s.spec.id > 0x7FFU);
        if (s.last.empty()) {
            sink.add(Severity::Error, log_end_, name,
                     std::format("id {} was expected every {} but never appears", id,
                                 ms(s.spec.period)));
            continue;
        }
        const std::int64_t period = s.spec.period.count();
        const std::int64_t tol = period * static_cast<std::int64_t>(s.spec.tolerance_percent) / 100;
        for (const auto &[stream, last] : s.last) {
            const std::int64_t silent = (log_end_ - last).count();
            if (silent > period + tol) {
                sink.add(Severity::Warning, log_end_, name,
                         std::format("id {} stopped: last seen at {}, the log goes on for {} more "
                                     "on {}",
                                     id_text(s.spec.id, stream.extended), ms(last),
                                     ms(Timestamp(silent)), stream.iface.view()));
            }
        }
    }
}

// ---- BusOffRule ----------------------------------------------------------------

BusOffRule::BusOffRule(Config config) : config_(std::move(config)) {
}

void BusOffRule::on_event(const Event &event, FindingSink &sink) {
    if (const auto *err = std::get_if<CanError>(&event)) {
        Iface &iface = ifaces_[err->iface];
        // SocketCAN sends this when the controller is restarted after a bus-off.
        if (err->has(can_err::kRestarted) && iface.bus_off_since.has_value()) {
            sink.add(Severity::Info, err->t, name,
                     std::format("{} was restarted after bus-off, {} later", err->iface.view(),
                                 ms(err->t - *iface.bus_off_since)));
            iface.bus_off_since.reset();
        }
        ++error_frames_;
        last_error_ = err->t;
        if (err->has(can_err::kAck)) {
            ++ack_errors_;
            if (!first_ack_reported_) {
                first_ack_reported_ = true;
                sink.add(Severity::Warning, err->t, name,
                         "ACK error: a frame was sent and no node acknowledged it (first one; "
                         "counted in the summary)");
            }
        } else if (err->has(can_err::kProtocol) || err->has(can_err::kBusError)) {
            ++protocol_errors_;
        } else if (!err->has(can_err::kBusOff)) {
            ++other_errors_;
        }
        if (!first_error_reported_ && !err->has(can_err::kBusOff)) {
            first_error_reported_ = true;
            sink.add(Severity::Warning, err->t, name,
                     std::format("first error frame on {} (class 0x{:X})", err->iface.view(),
                                 err->classes));
        }
        if (err->has(can_err::kBusOff)) {
            // canlite writes both an error frame and a state comment for the same moment.
            if (!iface.bus_off_reported.has_value() || *iface.bus_off_reported != err->t) {
                sink.add(Severity::Critical, err->t, name,
                         std::format("{} went bus-off: a node stopped sending after too many "
                                     "errors",
                                     err->iface.view()));
                iface.bus_off_reported = err->t;
            }
            if (!iface.bus_off_since.has_value()) {
                iface.bus_off_since = err->t;
            }
        }
        // error storm: storm_count error frames inside storm_window
        iface.error_times.push(err->t);
        const std::size_t n = config_.storm_count;
        const bool storm = iface.error_times.size() >= n;
        const Timestamp span =
            storm ? err->t - iface.error_times[iface.error_times.size() - n] : Timestamp{};
        const bool in_storm = storm && span <= config_.storm_window;
        if (in_storm && !iface.in_storm) {
            sink.add(Severity::Error, err->t, name,
                     std::format("error storm on {}: {} error frames within {}", err->iface.view(),
                                 n, ms(span)));
        }
        iface.in_storm = in_storm;
        return;
    }
    if (const auto *note = std::get_if<NodeStateNote>(&event)) {
        Iface &iface = ifaces_[note->iface];
        switch (note->state) {
        case NodeState::ErrorPassive:
            sink.add(Severity::Warning, note->t, name,
                     std::format("node {} on {} is error-passive (error counters above 127)",
                                 note->node, note->iface.view()));
            break;
        case NodeState::BusOff:
            if (!iface.bus_off_reported.has_value() || *iface.bus_off_reported != note->t) {
                sink.add(Severity::Critical, note->t, name,
                         std::format("node {} on {} went bus-off", note->node, note->iface.view()));
                iface.bus_off_reported = note->t;
            }
            if (!iface.bus_off_since.has_value()) {
                iface.bus_off_since = note->t;
            }
            break;
        case NodeState::ErrorActive:
            if (iface.bus_off_since.has_value()) {
                sink.add(Severity::Info, note->t, name,
                         std::format("node {} on {} recovered from bus-off after {}", note->node,
                                     note->iface.view(), ms(note->t - *iface.bus_off_since)));
                iface.bus_off_since.reset();
            }
            break;
        }
    }
}

void BusOffRule::finish(FindingSink &sink) {
    if (error_frames_ > 0) {
        sink.add(Severity::Info, last_error_, name,
                 std::format("{} error frames in total: {} ACK errors, {} protocol or bus errors, "
                             "{} other",
                             error_frames_, ack_errors_, protocol_errors_, other_errors_));
    }
    for (const auto &[iface_name, iface] : ifaces_) {
        if (iface.bus_off_since.has_value()) {
            sink.add(Severity::Error, *iface.bus_off_since, name,
                     std::format("{} was still bus-off when the log ended", iface_name.view()));
        }
    }
}

// ---- DuplicateIdRule -----------------------------------------------------------

void DuplicateIdRule::on_event(const Event &event, FindingSink &sink) {
    const auto *frame = std::get_if<CanFrame>(&event);
    if (frame == nullptr || frame->remote) {
        return;
    }
    State &s = states_[Key{frame->iface, frame->id, frame->extended}];
    ++s.frames;
    if (s.last.has_value()) {
        const std::int64_t gap = (frame->t - *s.last).count();
        if (s.learned_period == 0) {
            // Is this id periodic? Look at the last gaps: if the shortest is not far below the
            // median and the longest not far above it, call it periodic and remember how it looks.
            // Ids that are not periodic (diagnostic requests, ISO-TP bursts) are never judged.
            s.gaps.push(gap);
            constexpr std::size_t kLearn = 8;
            if (s.gaps.size() >= kLearn) {
                const std::int64_t median = std::max<std::int64_t>(median_of(s.gaps), 1);
                const auto [lo, hi] = std::ranges::minmax_element(s.gaps);
                if (*hi <= 2 * median && *lo * 2 >= median) {
                    s.learned_period = median;
                    s.learned_len = frame->len;
                    s.learned_fd = frame->fd;
                }
            }
        } else {
            ++s.frames_since_learned;
            if ((frame->len != s.learned_len || frame->fd != s.learned_fd) && !s.format_reported) {
                s.format_reported = true;
                sink.add(Severity::Warning, frame->t, name,
                         std::format("periodic id {} changes format ({} bytes, then {} bytes): "
                                     "suspected: two nodes use the same id",
                                     id_text(frame->id, frame->extended), s.learned_len,
                                     frame->len));
            }
            if (gap < s.learned_period / 4) {
                ++s.early_total;
            }
            // Two senders of one id make about every second frame early. A single burst (for
            // example after a bus-off recovery) is not enough: at least 3, and one in five.
            if (!s.early_reported && s.early_total >= 3 &&
                s.early_total * 5 >= s.frames_since_learned) {
                s.early_reported = true;
                sink.add(Severity::Warning, frame->t, name,
                         std::format("periodic id {} arrives much more often than its usual period "
                                     "of {} ({} of {} frames far too early): suspected: two nodes "
                                     "send this id",
                                     id_text(frame->id, frame->extended),
                                     ms(Timestamp(s.learned_period)), s.early_total,
                                     s.frames_since_learned));
            }
        }
    }
    s.last = frame->t;
}

void DuplicateIdRule::finish(FindingSink &sink) {
    for (const auto &[key, s] : states_) {
        if (s.early_total > 0) {
            sink.add(Severity::Info, s.last.value_or(Timestamp{}), name,
                     std::format("id {}: {} frames arrived far earlier than its usual period",
                                 id_text(key.id, key.extended), s.early_total));
        }
    }
}

// ---- I2cAckRule ----------------------------------------------------------------

void I2cAckRule::on_event(const Event &event, FindingSink &sink) {
    const auto *e = std::get_if<I2cEvent>(&event);
    if (e == nullptr) {
        return;
    }
    Bus &bus = buses_[e->bus];
    bus.last_t = e->t;
    switch (e->kind) {
    case I2cKind::Start:
    case I2cKind::RepeatedStart:
    case I2cKind::Stop:
        if (bus.addressed && bus.read && bus.last_read_acked) {
            sink.add(Severity::Warning, e->t, name,
                     std::format("master read from 0x{:02X} and ACKed the last byte; the last byte "
                                 "of a read should be NACKed",
                                 bus.addr));
        }
        bus.addressed = false;
        bus.nack_seen = false;
        bus.last_read_acked = false;
        break;
    case I2cKind::Address:
        bus.addr = e->value;
        bus.read = e->read;
        bus.byte_index = 0;
        bus.nack_seen = false;
        bus.last_read_acked = false;
        bus.addressed = e->ack;
        if (!e->ack) {
            ++nack_addr_;
            sink.add(Severity::Error, e->t, name,
                     std::format("no device answered address 0x{:02X} ({}): the address byte was "
                                 "NACKed",
                                 e->value, rw(e->read)));
        }
        break;
    case I2cKind::Data:
        if (!bus.addressed) {
            break; // the protocol rule reports data without an address
        }
        if (bus.nack_seen) {
            sink.add(
                Severity::Warning, e->t, name,
                std::format("master kept reading from 0x{:02X} after it NACKed a byte", bus.addr));
            bus.nack_seen = false;
        }
        ++bus.byte_index;
        if (bus.read) {
            bus.last_read_acked = e->ack;
            bus.nack_seen = !e->ack;
        } else if (!e->ack) {
            ++nack_data_;
            sink.add(Severity::Warning, e->t, name,
                     std::format("device 0x{:02X} refused byte {} (0x{:02X}) of a write", bus.addr,
                                 bus.byte_index, e->value));
        }
        break;
    }
}

void I2cAckRule::finish(FindingSink &sink) {
    Timestamp last{};
    for (const auto &[bus_name, bus] : buses_) {
        last = std::max(last, bus.last_t);
    }
    if (nack_addr_ + nack_data_ > 0) {
        sink.add(Severity::Info, last, name,
                 std::format("{} NACKed addresses and {} refused write bytes in total", nack_addr_,
                             nack_data_));
    }
}

// ---- I2cProtocolRule -----------------------------------------------------------

void I2cProtocolRule::on_event(const Event &event, FindingSink &sink) {
    const auto *e = std::get_if<I2cEvent>(&event);
    if (e == nullptr) {
        return;
    }
    Bus &bus = buses_[e->bus];
    bus.last_t = e->t;
    switch (e->kind) {
    case I2cKind::Start:
        if (bus.state != State::Idle) {
            sink.add(Severity::Error, e->t, name,
                     "START inside a transaction with no STOP before it (a repeated START should "
                     "be logged as RSTART)");
        }
        bus.state = State::Started;
        break;
    case I2cKind::RepeatedStart:
        if (bus.state == State::Idle) {
            sink.add(Severity::Error, e->t, name, "repeated START outside a transaction");
        }
        bus.state = State::Started;
        break;
    case I2cKind::Address:
        if (bus.state != State::Started) {
            sink.add(Severity::Error, e->t, name,
                     bus.state == State::Idle ? "address byte with no START before it"
                                              : "second address byte without a repeated START");
        }
        bus.state = State::InTransaction;
        break;
    case I2cKind::Data:
        if (bus.state != State::InTransaction) {
            sink.add(Severity::Error, e->t, name,
                     bus.state == State::Idle ? "data byte with no START before it"
                                              : "data byte before any address byte");
        }
        break;
    case I2cKind::Stop:
        if (bus.state == State::Idle) {
            sink.add(Severity::Warning, e->t, name, "STOP with no transaction running");
        } else if (bus.state == State::Started) {
            sink.add(Severity::Warning, e->t, name, "empty transaction: START followed by STOP");
        }
        bus.state = State::Idle;
        break;
    }
}

void I2cProtocolRule::finish(FindingSink &sink) {
    for (const auto &[bus_name, bus] : buses_) {
        if (bus.state != State::Idle) {
            sink.add(Severity::Warning, bus.last_t, name,
                     std::format("{}: the log ends inside a transaction (no STOP): cut off?",
                                 bus_name.view()));
        }
    }
}

// ---- I2cTimingRule -------------------------------------------------------------

void I2cTimingRule::on_event(const Event &event, FindingSink &sink) {
    const auto *e = std::get_if<I2cEvent>(&event);
    if (e == nullptr) {
        return;
    }
    Bus &bus = buses_[e->bus];
    switch (e->kind) {
    case I2cKind::Start:
    case I2cKind::RepeatedStart:
    case I2cKind::Stop:
        bus.prev_byte.reset();
        return;
    case I2cKind::Address:
        bus.prev_byte = e->t; // the time from START to here is not a whole byte
        return;
    case I2cKind::Data:
        break;
    }
    if (bus.prev_byte.has_value()) {
        const std::int64_t dt = (e->t - *bus.prev_byte).count(); // microseconds for 9 clocks
        if (dt > 0) {
            const double khz = 9000.0 / static_cast<double>(dt); // 9 clocks in dt microseconds
            if (khz > config_.i2c_max_khz * 1.05) { // 5 percent slack for rounding of times
                ++bus.fast_total;
                if (!bus.fast_reported) {
                    bus.fast_reported = true;
                    sink.add(Severity::Warning, e->t, name,
                             std::format("bytes {} us apart imply an SCL of {:.0f} kHz, above the "
                                         "{:.0f} kHz limit",
                                         dt, khz, config_.i2c_max_khz));
                }
            }
            bool slow = false;
            if (bus.recent.size() >= 8) {
                const std::int64_t typical = median_of(bus.recent);
                if (static_cast<double>(dt) >
                    config_.stretch_factor * static_cast<double>(typical)) {
                    slow = true;
                    ++bus.stretch_total;
                    if (!bus.stretch_reported) {
                        bus.stretch_reported = true;
                        sink.add(Severity::Info, e->t, name,
                                 std::format("a byte took {} us, {:.1f} times the typical {} us: "
                                             "clock stretching suspected (first one; counted in "
                                             "the summary)",
                                             dt,
                                             static_cast<double>(dt) / static_cast<double>(typical),
                                             typical));
                    }
                }
            }
            if (!slow) { // slow bytes do not teach the "typical" time
                bus.recent.push(dt);
            }
        }
    }
    bus.prev_byte = e->t;
}

void I2cTimingRule::finish(FindingSink &sink) {
    for (const auto &[bus_name, bus] : buses_) {
        if (bus.fast_total > 1 || bus.stretch_total > 1) {
            sink.add(Severity::Info, Timestamp{}, name,
                     std::format("{}: {} bytes above the speed limit, {} bytes with suspected "
                                 "stretching",
                                 bus_name.view(), bus.fast_total, bus.stretch_total));
        }
    }
}

} // namespace tl
