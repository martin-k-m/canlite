// Typed events: what a line of a trace log turns into.
#ifndef TRACELITE_EVENTS_HPP
#define TRACELITE_EVENTS_HPP

#include <array>
#include <chrono>
#include <cstdint>
#include <string_view>
#include <variant>

namespace tl {

// Time stamps are whole microseconds since the start of the log (or the epoch,
// for logs that carry one). Integers, so comparing and subtracting is exact.
using Timestamp = std::chrono::microseconds;

// A short name such as "can0" or "i2c1", stored inside the event so that an
// event never allocates. Longer names are cut to 15 characters.
class Name {
  public:
    static constexpr std::size_t kCapacity = 15;

    constexpr Name() = default;
    constexpr explicit Name(std::string_view text) noexcept {
        const std::size_t n = text.size() < kCapacity ? text.size() : kCapacity;
        for (std::size_t i = 0; i < n; ++i) {
            text_[i] = text[i];
        }
        len_ = static_cast<std::uint8_t>(n);
    }
    [[nodiscard]] constexpr std::string_view view() const noexcept {
        return {text_.data(), len_};
    }
    [[nodiscard]] constexpr bool empty() const noexcept {
        return len_ == 0;
    }
    constexpr auto operator<=>(const Name &) const = default;

  private:
    std::array<char, kCapacity> text_{};
    std::uint8_t len_{0};
};

// ---- CAN -------------------------------------------------------------------

struct CanFrame {
    Timestamp t{};
    Name iface;
    std::uint32_t id{0}; // 11 or 29 bits
    bool extended{false};
    bool remote{false};
    bool fd{false};
    bool brs{false};
    bool esi{false};
    std::uint8_t len{0};
    std::array<std::uint8_t, 64> data{};
    bool operator==(const CanFrame &) const = default;
};

// Error classes, the same bit values as linux/can/error.h (and as canlite).
namespace can_err {
inline constexpr std::uint32_t kFlag = 0x20000000U; // set in the id of an error frame
inline constexpr std::uint32_t kTxTimeout = 0x001U;
inline constexpr std::uint32_t kLostArb = 0x002U;
inline constexpr std::uint32_t kController = 0x004U;
inline constexpr std::uint32_t kProtocol = 0x008U;
inline constexpr std::uint32_t kTransceiver = 0x010U;
inline constexpr std::uint32_t kAck = 0x020U;
inline constexpr std::uint32_t kBusOff = 0x040U;
inline constexpr std::uint32_t kBusError = 0x080U;
inline constexpr std::uint32_t kRestarted = 0x100U;
} // namespace can_err

struct CanError {
    Timestamp t{};
    Name iface;
    std::uint32_t classes{0}; // can_err::* bits
    [[nodiscard]] constexpr bool has(std::uint32_t bit) const noexcept {
        return (classes & bit) != 0U;
    }
    bool operator==(const CanError &) const = default;
};

enum class NodeState : std::uint8_t { ErrorActive, ErrorPassive, BusOff };

// A comment line that canlite writes when a simulated node changes state:
//   # (0.133454) can0 node 0 is now error-passive
struct NodeStateNote {
    Timestamp t{};
    Name iface;
    int node{0};
    NodeState state{NodeState::ErrorActive};
    bool operator==(const NodeStateNote &) const = default;
};

// ---- I2C -------------------------------------------------------------------

enum class I2cKind : std::uint8_t { Start, RepeatedStart, Address, Data, Stop };

struct I2cEvent {
    Timestamp t{};
    Name bus;
    I2cKind kind{I2cKind::Start};
    std::uint8_t value{0}; // address (7 bit) or data byte
    bool read{false};      // Address: direction of the transaction
    bool ack{false};       // Address and Data: the ninth bit was an ACK
    bool operator==(const I2cEvent &) const = default;
};

using Event = std::variant<CanFrame, CanError, NodeStateNote, I2cEvent>;

[[nodiscard]] Timestamp time_of(const Event &event);

[[nodiscard]] std::string_view to_string(NodeState state) noexcept;
[[nodiscard]] std::string_view to_string(I2cKind kind) noexcept;

} // namespace tl

#endif
