#include "atlas/postgres/codec.hpp"

#include <cerrno>
#include <cmath>
#include <concepts>
#include <cstdlib>
#include <locale.h>
#include <string>
#if defined(__APPLE__)
#include <xlocale.h>
#endif

namespace atlas::detail {

namespace {

// libc++ offers the floating-point std::from_chars only from macOS 26 on, so
// this uses strtod_l. The fixed "C" locale keeps the decimal separator a dot
// whatever locale the process has selected.
template <std::floating_point T>
[[nodiscard]] auto parse(std::string_view text) -> std::optional<T> {
    // strtod also takes leading blanks, a plus sign and hexadecimal, none of
    // which PostgreSQL emits.
    if (text.empty() || std::string_view{" \t\n\v\f\r+"}.contains(text.front()) ||
        text.find_first_of("xX") != std::string_view::npos) {
        return std::nullopt;
    }

    static const locale_t c_locale = ::newlocale(LC_ALL_MASK, "C", nullptr);
    const std::string terminated{text};
    char *end = nullptr;
    T value{};
    errno = 0;
    if constexpr (std::same_as<T, float>) {
        value = ::strtof_l(terminated.c_str(), &end, c_locale);
    } else {
        value = ::strtod_l(terminated.c_str(), &end, c_locale);
    }

    if (end != terminated.c_str() + terminated.size()) {
        return std::nullopt;
    }
    // ERANGE is also set for subnormal values, which are valid.
    if (errno == ERANGE && std::isinf(value)) {
        return std::nullopt;
    }
    return value;
}

} // namespace

auto parse_float(std::string_view text) -> std::optional<float> {
    return parse<float>(text);
}

auto parse_double(std::string_view text) -> std::optional<double> {
    return parse<double>(text);
}

} // namespace atlas::detail
