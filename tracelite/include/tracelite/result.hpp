// A value or an error, in one type. C++20 has no std::expected, so this is a
// small one with the same idea: the caller must look at which one it got.
#ifndef TRACELITE_RESULT_HPP
#define TRACELITE_RESULT_HPP

#include <cstddef>
#include <string>
#include <utility>
#include <variant>

namespace tl {

struct ParseError {
    std::size_t line{0}; // 1-based line number, 0 if unknown
    std::string message;
    bool operator==(const ParseError &) const = default;
};

template <typename T> class Result {
  public:
    // cppcheck-suppress noExplicitConstructor
    Result(T value) : v_(std::move(value)) {
    } // NOLINT: implicit on purpose, like std::expected
    // cppcheck-suppress noExplicitConstructor
    Result(ParseError error) : v_(std::move(error)) {
    } // NOLINT: implicit on purpose

    [[nodiscard]] bool has_value() const noexcept {
        return v_.index() == 0;
    }
    [[nodiscard]] explicit operator bool() const noexcept {
        return has_value();
    }

    // value() and error() throw std::bad_variant_access if you ask for the wrong one.
    [[nodiscard]] T &value() & {
        return std::get<0>(v_);
    }
    [[nodiscard]] const T &value() const & {
        return std::get<0>(v_);
    }
    [[nodiscard]] T &&value() && {
        return std::get<0>(std::move(v_));
    }
    [[nodiscard]] const ParseError &error() const & {
        return std::get<1>(v_);
    }

    template <typename U> [[nodiscard]] T value_or(U &&fallback) const & {
        return has_value() ? value() : static_cast<T>(std::forward<U>(fallback));
    }

  private:
    std::variant<T, ParseError> v_;
};

} // namespace tl

#endif
