#pragma once

// Generates the migration between two schemas:
//
//   generate_migration(from, to, renames) — the text of up.sql, the new schema with
//                                           every constraint named, and what changed
//
// SPEC-0010, rules 24 to 30, says what is written and in which order. Nothing here
// opens a file, connects to a database or throws on bad input.

#include "atlas/migrate/schema.hpp"
#include "atlas/pg/error.hpp"

#include <cstddef>
#include <expected>
#include <optional>
#include <string>
#include <vector>

namespace atlas::migrate {

// Both names must have the same schema: a rename does not move a table.
struct table_rename {
    table_name from{};
    table_name to{};
};

struct column_rename {
    table_name table{}; // its new name, if the table is renamed too
    std::string from{};
    std::string to{};
};

// Atlas cannot tell a rename from a drop and an add, so a person declares it.
struct renames {
    std::vector<table_rename> tables{};
    std::vector<column_rename> columns{};
};

struct dropped_object {
    table_name table{};                  // for a column, the new name of its table
    std::optional<std::string> column{}; // empty when the whole table is dropped

    [[nodiscard]] auto operator==(const dropped_object &) const -> bool = default;
};

struct migration {
    schema contents{};                   // the new schema, with names, sorted as a snapshot
    std::string up_sql{};                // empty when nothing changed
    std::vector<std::string> changes{};  // one line for each; empty when nothing changed
    std::vector<dropped_object> drops{}; // includes those that a person has to write
    std::vector<std::string> warnings{}; // the text of each `-- warning:` comment
    std::size_t steps_by_hand{};         // sections that a person has to write
};

// `from` is the schema of the newest snapshot, whose constraints all have names, or an
// empty one for the first migration. `to` comes from describe(); names in it are
// ignored. The order of tables, columns and constraints is not a change.
//
// It is an error if a schema is not valid, if a rename does not match the two schemas,
// or if a statement would have a line that reads as an Atlas instruction.
[[nodiscard]] auto generate_migration(const schema &from, const schema &to, const renames &declared = {})
    -> std::expected<migration, pg::error>;

} // namespace atlas::migrate
