#pragma once

// The `apply` command (SPEC-0011, rules 3, 4, 9 and 13 to 22).

#include "atlas/pg/error.hpp"
#include "command_line.hpp"

#include <expected>
#include <filesystem>
#include <iosfwd>

namespace atlas::migrate::detail {

// Runs the pending migrations in order and stops at the first that fails. It writes to
// `output` what it does, at once. `directory` is for when the options have none.
[[nodiscard]] auto apply(const apply_options &options, const std::filesystem::path &directory, std::ostream &output)
    -> std::expected<void, pg::error>;

} // namespace atlas::migrate::detail
