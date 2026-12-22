// libFuzzer target: any bytes at all go through the parser and the whole rule set. Nothing may
// crash, hang, or trip a sanitizer, and every parsed event must satisfy its basic invariants.
#include <cstdint>
#include <cstdlib>
#include <string_view>

#include "tracelite/checker.hpp"
#include "tracelite/parse.hpp"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
    const std::string_view text(reinterpret_cast<const char *>(data), size);
    tl::Config config;
    config.rates.push_back({0x100, 4, std::chrono::milliseconds(10)});
    config.periods.push_back({0x100, std::chrono::milliseconds(10), 20});
    tl::DefaultChecker checker(config);
    const tl::ParseSummary summary = tl::parse_text(text, [&](const tl::Event &event) {
        if (const auto *frame = std::get_if<tl::CanFrame>(&event)) {
            if (frame->len > 64 || (!frame->fd && frame->len > 8) ||
                (!frame->extended && frame->id > 0x7FFU) || frame->id > 0x1FFFFFFFU) {
                std::abort();
            }
        }
        checker.feed(event);
    });
    checker.finish();
    if (summary.events + summary.skipped + summary.error_count != summary.lines) {
        std::abort();
    }
    return 0;
}
