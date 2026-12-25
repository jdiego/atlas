#include "text.hpp"

#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <string_view>

namespace atlas::migrate::detail {

namespace {

// Removes the first character from text and returns its code point, or nullopt
// when text does not start with valid UTF-8.
[[nodiscard]] auto take_code_point(std::string_view &text) -> std::optional<char32_t> {
    const auto byte_at = [&](std::size_t index) { return static_cast<std::uint8_t>(text[index]); };

    const auto first = byte_at(0);
    std::size_t length = 1;
    char32_t code_point = first;
    char32_t smallest = 0; // with this length; anything below it is overlong
    if (first >= 0xF0 && first <= 0xF7) {
        length = 4;
        code_point = first & 0x07U;
        smallest = 0x10000;
    } else if (first >= 0xE0 && first < 0xF0) {
        length = 3;
        code_point = first & 0x0FU;
        smallest = 0x800;
    } else if (first >= 0xC0 && first < 0xE0) {
        length = 2;
        code_point = first & 0x1FU;
        smallest = 0x80;
    } else if (first >= 0x80) {
        return std::nullopt;
    }
    if (text.size() < length) {
        return std::nullopt;
    }
    for (std::size_t index = 1; index < length; ++index) {
        if ((byte_at(index) & 0xC0U) != 0x80U) {
            return std::nullopt;
        }
        code_point = (code_point << 6U) | (byte_at(index) & 0x3FU);
    }
    const bool is_surrogate = code_point >= 0xD800 && code_point <= 0xDFFF;
    if (code_point < smallest || is_surrogate || code_point > 0x10FFFF) {
        return std::nullopt;
    }
    text.remove_prefix(length);
    return code_point;
}

[[nodiscard]] auto is_control(char32_t code_point) -> bool {
    return code_point < 0x20 || (code_point >= 0x7F && code_point < 0xA0);
}

} // namespace

auto is_utf8(std::string_view text) -> bool {
    while (!text.empty()) {
        if (!take_code_point(text)) {
            return false;
        }
    }
    return true;
}

auto has_control_character(std::string_view text) -> bool {
    while (!text.empty()) {
        const auto code_point = take_code_point(text);
        if (code_point && is_control(*code_point)) {
            return true;
        }
        if (!code_point) {
            text.remove_prefix(1);
        }
    }
    return false;
}

auto printable(std::string_view name) -> std::string {
    std::string text{'"'};
    while (!name.empty()) {
        auto rest = name;
        const auto code_point = take_code_point(rest);
        const auto length = code_point ? name.size() - rest.size() : 1;
        for (const char byte : name.substr(0, length)) {
            if (code_point && !is_control(*code_point)) {
                text.push_back(byte);
            } else {
                text += std::format("\\x{:02X}", static_cast<std::uint8_t>(byte));
            }
        }
        name.remove_prefix(length);
    }
    text.push_back('"');
    return text;
}

} // namespace atlas::migrate::detail
