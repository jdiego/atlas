#pragma once

// The table public.atlas_migrations, which says what a database has (SPEC-0011, rules 10
// to 12).

#include "atlas/pg/connection.hpp"
#include "atlas/pg/error.hpp"
#include "history.hpp"

#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace atlas::migrate::detail {

inline constexpr std::string_view history_table = "public.atlas_migrations";

struct history_row {
    std::int64_t number{};
    std::string name{}; // the folder
    std::string checksum{};
    bool is_finished{};
};

struct recorded_history {
    bool has_table{};
    std::vector<history_row> migrations{}; // by number
};

// The SHA-256 of up.sql, the same with Windows line endings as without.
[[nodiscard]] auto checksum_of(std::string_view up_sql) -> std::string;

// Reads the table. It is an error if the table is not as this version of Atlas creates
// it, or if the role cannot read it and write in it. A table that does not exist is not
// one, if the role can create it.
[[nodiscard]] auto read_history_table(pg::connection &connection) -> std::expected<recorded_history, pg::error>;

[[nodiscard]] auto create_history_table(pg::connection &connection) -> std::expected<void, pg::error>;

// Adds the row of a migration, in the transaction that is open, if there is one.
[[nodiscard]] auto record_migration(pg::connection &connection, const stored_migration &migration, bool is_finished)
    -> std::expected<void, pg::error>;

// Names the first migration that is not the same in the files and in the table, or that
// is missing in the table before another one. The table can have more than the files.
[[nodiscard]] auto compare_history(std::span<const stored_migration> files, std::span<const history_row> rows)
    -> std::expected<void, pg::error>;

} // namespace atlas::migrate::detail
