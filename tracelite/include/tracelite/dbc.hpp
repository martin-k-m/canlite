// The DBC file: which signals sit where in which CAN frame.
//
// Only the two statements that decide how a frame is decoded are used:
//
//   BO_ <id> <name>: <size> <sender>                       one message (bit 31 of id = 29-bit id)
//    SG_ <name> : <start>|<length>@<order><sign> (<factor>,<offset>) [<min>|<max>] "<unit>" <nodes>
//
// <order> is 1 for Intel (little endian) and 0 for Motorola (big endian); <sign> is + or -.
// Multiplexed and floating point signals are refused with a message, never decoded wrongly.
#ifndef TRACELITE_DBC_HPP
#define TRACELITE_DBC_HPP

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "tracelite/result.hpp"

namespace tl {

struct Signal {
    std::string name;
    std::string unit;     // UTF-8, without control characters
    std::size_t start{0}; // DBC bit number: bit n is bit (n % 8) of byte (n / 8)
    std::size_t length{0};
    bool big_endian{false};
    bool is_signed{false};
    double factor{1.0};
    double offset{0.0};
    double minimum{0.0};
    double maximum{0.0};

    // In a DBC file [0|0] means "no range given".
    [[nodiscard]] bool has_range() const noexcept {
        return minimum != 0.0 || maximum != 0.0;
    }
};

struct Message {
    std::uint32_t id{0};
    bool extended{false};
    std::string name;
    std::size_t size{0}; // bytes
    std::vector<Signal> signals;
};

struct Dbc {
    static constexpr std::size_t kMaxBytes = 64;    // the largest CAN FD frame
    static constexpr std::size_t kMaxSignals = 512; // per message: one for every bit

    // The key is (id, extended): standard id 0x100 and extended id 0x100 are different frames.
    std::map<std::pair<std::uint32_t, bool>, Message> messages;

    [[nodiscard]] const Message *find(std::uint32_t id, bool extended) const {
        const auto it = messages.find({id, extended});
        return it == messages.end() ? nullptr : &it->second;
    }
};

// The length of the UTF-8 sequence that `s` (not empty) starts with, or 0 if it does not start
// with one.
[[nodiscard]] std::size_t utf8_length(std::string_view s) noexcept;

// Read the text of a DBC file. The error carries the line number and what is wrong.
[[nodiscard]] Result<Dbc> parse_dbc(std::string_view text);

} // namespace tl

#endif
