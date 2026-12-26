#pragma once

// What a database has compared with the directory, and how the commands that connect to
// a database say it (SPEC-0011, rules 1, 3, 9 to 12 and 20).

#include "atlas/pg/connection.hpp"
#include "atlas/pg/error.hpp"
#include "history.hpp"
#include "history_table.hpp"

#include <cstddef>
#include <expected>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace atlas::migrate::detail {

[[nodiscard]] auto refused(std::string message) -> std::unexpected<pg::error>;

// Reads and checks the files. Unlike for make and check, no migrations is an error: the
// path may be wrong.
[[nodiscard]] auto read_migrations(const std::filesystem::path &directory)
    -> std::expected<std::vector<stored_migration>, pg::error>;

// Where the migration that a person named is in `files`, which are not empty. `who` is
// what needs it, such as "adopt", for the error.
[[nodiscard]] auto find_migration(std::span<const stored_migration> files, const std::string &name,
                                  const std::filesystem::path &directory, std::string_view who)
    -> std::expected<std::size_t, pg::error>;

// Reads the history and checks that it matches the files.
[[nodiscard]] auto read_matching_history(pg::connection &connection, std::span<const stored_migration> files,
                                         history_access access) -> std::expected<recorded_history, pg::error>;

// The files that the database does not have, when the history matches them.
[[nodiscard]] auto pending_migrations(std::span<const stored_migration> files, std::span<const history_row> rows)
    -> std::span<const stored_migration>;

// Names the migrations that the database has and the directory does not, one on each
// line. Empty when there are none.
[[nodiscard]] auto describe_later(std::span<const stored_migration> files, std::span<const history_row> rows)
    -> std::string;

// Names the first migration that is unfinished, and says what a person can do. Empty when
// there is none. `may_be_running` is whether another session has the lock of the
// migrations.
[[nodiscard]] auto describe_unfinished(std::span<const stored_migration> files, std::span<const history_row> rows,
                                       bool may_be_running = false) -> std::optional<std::string>;

// What a person can do about an unfinished migration that is in the directory, and why
// Atlas cannot do it.
[[nodiscard]] auto way_out(std::string_view folder) -> std::string;

} // namespace atlas::migrate::detail
