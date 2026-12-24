#include "tracelite/stats.hpp"

#include <algorithm>

namespace tl {

void StatsRule::on_event(const Event &event, FindingSink &) {
    const Timestamp t = time_of(event);
    if (!any_) {
        first_ = t;
        any_ = true;
    }
    last_ = std::max(last_, t);

    if (const auto *frame = std::get_if<CanFrame>(&event)) {
        ++can_frames_;
        CanIdStats &s = can_ids_[CanIdKey{frame->iface, frame->id, frame->extended}];
        if (s.frames == 0) {
            s.first = t;
        } else {
            s.gap_us.add(static_cast<double>((t - s.last).count()));
        }
        ++s.frames;
        s.last = t;
        s.min_len = std::min(s.min_len, frame->len);
        s.max_len = std::max(s.max_len, frame->len);
        s.fd = s.fd || frame->fd;
    } else if (std::holds_alternative<CanError>(event)) {
        ++error_frames_;
    } else if (std::holds_alternative<NodeStateNote>(event)) {
        ++state_notes_;
    } else if (const auto *i2c = std::get_if<I2cEvent>(&event)) {
        ++i2c_events_;
        Transaction &now = current_[i2c->bus];
        switch (i2c->kind) {
        case I2cKind::Address: {
            now.addr = i2c->value;
            now.read = i2c->read;
            I2cAddressStats &a = i2c_addresses_[i2c->value];
            ++a.transactions;
            if (!i2c->ack) {
                ++a.nacked;
                now.addr.reset(); // nothing will follow
            }
            break;
        }
        case I2cKind::Data:
            if (now.addr.has_value()) {
                I2cAddressStats &a = i2c_addresses_[*now.addr];
                if (now.read) {
                    ++a.bytes_read;
                } else if (i2c->ack) {
                    ++a.bytes_written;
                }
            }
            break;
        case I2cKind::Stop:
            now.addr.reset();
            break;
        case I2cKind::Start:
        case I2cKind::RepeatedStart:
            break;
        }
    }
}

} // namespace tl
