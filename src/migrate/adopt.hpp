#pragma once

// The `adopt` command (SPEC-0011, rules 4, 13, 14 and 23 to 25).

#include "atlas/pg/error.hpp"
#include "command_line.hpp"

#include <expected>
#include <filesystem>
#include <iosfwd>

namespace atlas::migrate::detail {

// Records the migration of the options, and the pending ones before it, as applied. It
// runs none of them. It writes to `output` what it does.
[[nodiscard]] auto adopt(const database_options &options, const std::filesystem::path &directory, std::ostream &output)
    -> std::expected<void, pg::error>;

} // namespace atlas::migrate::detail
