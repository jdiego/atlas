#pragma once

// The `plan` and `status` commands, which only read (SPEC-0011, rules 6 to 9).

#include "atlas/pg/error.hpp"
#include "command_line.hpp"

#include <expected>
#include <filesystem>
#include <iosfwd>

namespace atlas::migrate::detail {

// Lists the pending migrations, with what a person should know before they run. It is an
// error if one is unfinished.
[[nodiscard]] auto plan(const database_options &options, const std::filesystem::path &directory, std::ostream &output)
    -> std::expected<void, pg::error>;

// Lists every migration with its state. It is an error if one is pending or unfinished,
// so that a deployment can test if a database is ready.
[[nodiscard]] auto status(const database_options &options, const std::filesystem::path &directory, std::ostream &output)
    -> std::expected<void, pg::error>;

} // namespace atlas::migrate::detail
