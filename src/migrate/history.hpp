#pragma once

// The migrations directory on disk (SPEC-0009, "Decision", and SPEC-0010, rules 15 to 18
// and 32). Nothing here throws when a file cannot be read or written.

#include "atlas/migrate/schema.hpp"
#include "atlas/pg/error.hpp"

#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace atlas::migrate::detail {

struct stored_migration {
    std::uint64_t number{};
    std::string folder{};
    std::string up_sql{};
};

struct history {
    std::vector<stored_migration> migrations{}; // in order, numbered from 1
    // Where the next migration starts from.
    std::optional<std::string> newest{}; // its folder; empty when there are no migrations
    std::uint64_t newest_number{};
    schema contents{}; // after the newest migration
};

// The files of a new migration. `folder` is its name, such as 0002_add_user_phone.
struct migration_files {
    std::string folder{};
    std::string up_sql{};
    std::string schema_json{};
};

// Whether make accepts the name: lower-case letters, digits and underscores.
[[nodiscard]] auto is_migration_name(std::string_view name) -> bool;

// Four digits or more, so that the folders are listed in order: 0002_add_user_phone.
[[nodiscard]] auto migration_folder(std::uint64_t number, std::string_view name) -> std::string;

// Reads and checks every file. A directory that does not exist is an empty history. The
// message of the error has every problem, one on each line.
[[nodiscard]] auto read_history(const std::filesystem::path &directory) -> std::expected<history, pg::error>;

// Writes the folder and then `head`, so that a write that fails leaves files that
// read_history() refuses. It never writes over a migration.
[[nodiscard]] auto write_migration(const std::filesystem::path &directory, const migration_files &files)
    -> std::expected<void, pg::error>;

} // namespace atlas::migrate::detail
