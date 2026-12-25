#include "instructions.hpp"

#include <string_view>

namespace atlas::migrate::detail {

auto take_line(std::string_view &text) -> std::string_view {
    const auto end = text.find_first_of("\r\n");
    const auto line = text.substr(0, end);
    if (end == std::string_view::npos) {
        text = {};
    } else {
        text.remove_prefix(end + (text.substr(end).starts_with("\r\n") ? 2 : 1));
    }
    return line;
}

auto is_instruction(std::string_view line) -> bool {
    std::string_view expected = "--atlas:";
    for (const char character : line) {
        if (blanks.contains(character)) {
            continue;
        }
        const bool is_upper = character >= 'A' && character <= 'Z';
        if ((is_upper ? static_cast<char>(character - 'A' + 'a') : character) != expected.front()) {
            return false;
        }
        expected.remove_prefix(1);
        if (expected.empty()) {
            return true;
        }
    }
    return false;
}

auto has_instruction(std::string_view text) -> bool {
    while (!text.empty()) {
        if (is_instruction(take_line(text))) {
            return true;
        }
    }
    return false;
}

} // namespace atlas::migrate::detail
