// libFuzzer target for the DBC reader: any bytes at all are offered as a DBC file. Nothing may
// crash, hang or trip a sanitizer, and whatever loads must be safe to decode.
#include <cstdint>
#include <cstdlib>
#include <string_view>
#include <vector>

#include "tracelite/dbc.hpp"
#include "tracelite/decode.hpp"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
    const std::string_view text(reinterpret_cast<const char *>(data), size);
    const tl::Result<tl::Dbc> dbc = tl::parse_dbc(text);
    if (!dbc) {
        if (dbc.error().message.empty()) {
            std::abort();
        }
        return 0;
    }
    for (const auto &[key, message] : dbc.value().messages) {
        // a frame of exactly the message size, filled from the input, so ASan sees an over-read
        std::vector<std::uint8_t> frame(message.size);
        for (std::size_t i = 0; i < frame.size(); ++i) {
            frame[i] = data[i % size];
        }
        for (const tl::Signal &signal : message.signals) {
            if (tl::bytes_needed(signal) > frame.size()) {
                std::abort();
            }
            const double value = tl::physical_value(tl::extract_raw(frame, signal), signal);
            static_cast<void>(tl::out_of_range(value, signal));
        }
    }
    return 0;
}
