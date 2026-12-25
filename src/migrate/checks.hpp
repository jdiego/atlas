#pragma once

// What every schema must satisfy, whether it comes from a mapping or a snapshot
// (SPEC-0010, rule 6).

#include "atlas/migrate/schema.hpp"
#include "atlas/pg/error.hpp"

#include <expected>
#include <optional>
#include <string>
#include <string_view>

namespace atlas::migrate::detail {

// What is wrong with a schema, table, column or constraint name, if anything.
[[nodiscard]] auto name_problem(std::string_view name) -> std::optional<std::string>;

// The name as a mapping spells it: app.users.
[[nodiscard]] auto spelled_name(const table_name &name) -> std::string;

// Checks the names and the text of a table and its columns.
[[nodiscard]] auto check_table(const table &table) -> std::expected<void, pg::error>;

} // namespace atlas::migrate::detail
