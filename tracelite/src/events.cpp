#include "tracelite/events.hpp"

namespace tl {

Timestamp time_of(const Event &event) {
    return std::visit([](const auto &e) { return e.t; }, event);
}

std::string_view to_string(NodeState state) noexcept {
    switch (state) {
    case NodeState::ErrorActive:
        return "error-active";
    case NodeState::ErrorPassive:
        return "error-passive";
    case NodeState::BusOff:
        return "bus-off";
    }
    return "unknown";
}

std::string_view to_string(I2cKind kind) noexcept {
    switch (kind) {
    case I2cKind::Start:
        return "START";
    case I2cKind::RepeatedStart:
        return "RSTART";
    case I2cKind::Address:
        return "ADDR";
    case I2cKind::Data:
        return "DATA";
    case I2cKind::Stop:
        return "STOP";
    }
    return "unknown";
}

} // namespace tl
