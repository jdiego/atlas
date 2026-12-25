#pragma once

// Checks on text from a mapping or a file, and how to show it in an error.

#include <string>
#include <string_view>

namespace atlas::migrate::detail {

[[nodiscard]] auto is_utf8(std::string_view text) -> bool;
[[nodiscard]] auto has_control_character(std::string_view text) -> bool;

// Puts text between quotes, in a form that is safe to print.
[[nodiscard]] auto printable(std::string_view text) -> std::string;

} // namespace atlas::migrate::detail
