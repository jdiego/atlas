#pragma once

// The text of up.sql (SPEC-0009, rules 9 to 16, and SPEC-0010, rules 24 to 26 and 32).

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace atlas::migrate::detail {

// A comment is one line, so each line break in the text becomes a space.
[[nodiscard]] auto on_one_line(std::string_view text) -> std::string;

// Adds a section at the end, with a marker before it if it is not the first. It has an
// instruction, unless that is empty, then the comments, then the statement.
void append_section(std::string &up_sql, std::string_view instruction, const std::vector<std::string> &comments,
                    std::string_view statement);

// Adds a section that a person has to replace. Its statement always fails, so a tool that
// does not know Atlas stops there.
void append_step_by_hand(std::string &up_sql, const std::vector<std::string> &comments);

// Says at the top of the file that it drops a table or a column.
void mark_destructive(std::string &up_sql);

struct section {
    std::size_t line{}; // the number of its first line in the file
    std::string text{}; // its lines, each with \n at the end

    [[nodiscard]] auto operator==(const section &) const -> bool = default;
};

// Finds the markers by reading lines, not SQL. The same for a file with Windows line endings as for one without.
[[nodiscard]] auto read_sections(std::string_view up_sql) -> std::vector<section>;

// Whether the file asks to run outside a transaction.
[[nodiscard]] auto runs_without_transaction(std::string_view up_sql) -> bool;

// Whether the file says that it drops a table or a column.
[[nodiscard]] auto is_destructive(std::string_view up_sql) -> bool;

// The lines of the file that start with `-- warning:`, which make writes above a statement
// that can fail or rewrites a table. They are ready to print.
[[nodiscard]] auto read_warnings(std::string_view up_sql) -> std::vector<std::string>;

// What `check` finds wrong in the file, with the line of each problem. A step that is
// not written yet is a problem too.
[[nodiscard]] auto up_sql_problems(std::string_view up_sql) -> std::vector<std::string>;

} // namespace atlas::migrate::detail
