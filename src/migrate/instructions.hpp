#pragma once

// The lines of up.sql that Atlas reads (SPEC-0009, rules 9 to 11, and SPEC-0010,
// rule 24).

#include <string_view>

namespace atlas::migrate::detail {

inline constexpr std::string_view next_instruction = "-- atlas: next";
inline constexpr std::string_view destructive_instruction = "-- atlas: destructive";
inline constexpr std::string_view no_transaction_instruction = "-- atlas: no-transaction";
inline constexpr std::string_view todo_instruction = "-- atlas: todo";

// What may be between the words of a line.
inline constexpr std::string_view blanks = " \t\v\f";

// Removes the first line from text and returns it without its end, which is \n, \r\n or
// \r. PostgreSQL ends a comment at each of them.
[[nodiscard]] auto take_line(std::string_view &text) -> std::string_view;

// Whether a line starts with `--atlas:`, ignoring blanks and letter case. Such a line
// must be an instruction, even inside a string.
[[nodiscard]] auto is_instruction(std::string_view line) -> bool;

// Whether any line of text is one.
[[nodiscard]] auto has_instruction(std::string_view text) -> bool;

} // namespace atlas::migrate::detail
