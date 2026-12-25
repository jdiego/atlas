#pragma once

// Declared renames (SPEC-0010, rule 19).

#include "atlas/migrate/generate.hpp"
#include "atlas/migrate/schema.hpp"
#include "atlas/pg/error.hpp"

#include <expected>

namespace atlas::migrate::detail {

// The old schema with every table and column under its new name, also where a
// constraint names them. Constraints keep their own names. It is an error if a rename
// does not match the two schemas.
[[nodiscard]] auto apply_renames(schema from, const schema &to, const renames &declared)
    -> std::expected<schema, pg::error>;

} // namespace atlas::migrate::detail
