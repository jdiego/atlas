#include "instructions.hpp"

#include <string_view>

namespace atlas::migrate::detail {

namespace {

[[nodiscard]] auto is_instruction(std::string_view line) -> bool {
    constexpr std::string_view blanks = " \t\v\f";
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

} // namespace

auto has_instruction(std::string_view text) -> bool {
    while (true) {
        const auto end = text.find_first_of("\r\n");
        if (is_instruction(text.substr(0, end))) {
            return true;
        }
        if (end == std::string_view::npos) {
            return false;
        }
        text.remove_prefix(end + 1);
    }
}

} // namespace atlas::migrate::detail
