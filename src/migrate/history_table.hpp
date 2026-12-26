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
    bool is_adopted{};
    std::string applied_at{}; // in UTC, for a person; empty while it is unfinished
};

// What a command does with the table. To write in it, apply and adopt also have to read
// it, and to create it if it does not exist.
enum class history_access : std::uint8_t { read, write };

struct recorded_history {
    bool has_table{};
    std::vector<history_row> migrations{}; // by number
};

// The SHA-256 of up.sql, the same with Windows line endings as without.
[[nodiscard]] auto checksum_of(std::string_view up_sql) -> std::string;

// Reads the table. It is an error if the table is not as this version of Atlas creates
// it, or if the role does not have the privileges for `access`. A table that does not
// exist is not one, unless the role has to create it and cannot.
[[nodiscard]] auto read_history_table(pg::connection &connection, history_access access)
    -> std::expected<recorded_history, pg::error>;

// Creates it, and then checks the privileges on it.
[[nodiscard]] auto create_history_table(pg::connection &connection) -> std::expected<void, pg::error>;

// Adds the row of a migration, in the transaction that is open, if there is one.
[[nodiscard]] auto record_migration(pg::connection &connection, const stored_migration &migration, bool is_finished)
    -> std::expected<void, pg::error>;

// Changes the row of an unfinished migration: it gets the checksum of the file as it is
// now, and the time if it finished. It is an error if there is no such row.
[[nodiscard]] auto update_migration(pg::connection &connection, const stored_migration &migration, bool is_finished)
    -> std::expected<void, pg::error>;

// Records a migration that Atlas did not run. If it has a row, that one changes.
[[nodiscard]] auto record_adopted(pg::connection &connection, const stored_migration &migration)
    -> std::expected<void, pg::error>;

// Names the first migration that is not the same in the files and in the table, or that
// is missing in the table before another one. The table can have more than the files.
[[nodiscard]] auto compare_history(std::span<const stored_migration> files, std::span<const history_row> rows)
    -> std::expected<void, pg::error>;

} // namespace atlas::migrate::detail
