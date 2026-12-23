// Helpers shared by the test files.
#ifndef TRACELITE_TEST_SUPPORT_HPP
#define TRACELITE_TEST_SUPPORT_HPP

#include <fstream>
#include <sstream>
#include <string>
#include <string_view>

#include "doctest.h"
#include "tracelite/checker.hpp"
#include "tracelite/parse.hpp"

namespace support {

// Parse one line that must be a valid event.
inline tl::Event event_of(std::string_view line) {
    auto parsed = tl::parse_line(line);
    REQUIRE_MESSAGE(parsed.has_value(), line);
    REQUIRE_MESSAGE(parsed.value().has_value(), line);
    return *parsed.value();
}

struct Run {
    tl::DefaultChecker checker;
    tl::ParseSummary parse;
    explicit Run(const tl::Config &config) : checker(config) {
    }
    [[nodiscard]] const tl::FindingSink &findings() const {
        return checker.findings();
    }
};

// Run the default rules over a text.
inline Run run_rules(std::string_view text, const tl::Config &config = {}) {
    Run run(config);
    run.parse = tl::parse_text(text, [&](const tl::Event &e) { run.checker.feed(e); });
    run.checker.finish();
    return run;
}

// How many findings came from `rule` at `severity` with `needle` in the message.
inline std::size_t count_findings(const tl::FindingSink &sink, tl::Severity severity,
                                  std::string_view rule, std::string_view needle = "") {
    std::size_t n = 0;
    for (const tl::Finding &f : sink.all()) {
        if (f.severity == severity && f.rule == rule &&
            f.message.find(needle) != std::string::npos) {
            ++n;
        }
    }
    return n;
}

inline std::size_t count_rule(const tl::FindingSink &sink, std::string_view rule) {
    std::size_t n = 0;
    for (const tl::Finding &f : sink.all()) {
        n += (f.rule == rule) ? 1U : 0U;
    }
    return n;
}

inline std::string read_data_file(const std::string &name) {
    std::ifstream in(std::string(TRACELITE_TEST_DATA_DIR) + "/" + name, std::ios::binary);
    REQUIRE_MESSAGE(in.good(), name);
    std::ostringstream buffer;
    buffer << in.rdbuf();
    return buffer.str();
}

} // namespace support

#endif
