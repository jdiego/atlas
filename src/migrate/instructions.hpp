#pragma once

// The lines of up.sql that Atlas reads (SPEC-0009, rules 9 to 11, and SPEC-0010,
// rule 24).

#include <string_view>

namespace atlas::migrate::detail {

inline constexpr std::string_view next_instruction = "-- atlas: next";
inline constexpr std::string_view destructive_instruction = "-- atlas: destructive";
inline constexpr std::string_view todo_instruction = "-- atlas: todo";

// Whether any line of text starts with `--atlas:`, ignoring blanks and letter case.
// Such a line must be an instruction, even inside a string.
[[nodiscard]] auto has_instruction(std::string_view text) -> bool;

} // namespace atlas::migrate::detail
