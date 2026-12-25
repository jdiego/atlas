#pragma once

// Whether the parts of a schema fit together. describe() gives only schemas that do,
// but a snapshot is a file that a person can edit, and read_snapshot() does not check
// what its constraints refer to.

#include "atlas/migrate/schema.hpp"
#include "atlas/pg/error.hpp"

#include <cstdint>
#include <expected>

namespace atlas::migrate::detail {

enum class constraint_names : std::uint8_t { required, ignored };

[[nodiscard]] auto check_consistency(const schema &source, constraint_names names) -> std::expected<void, pg::error>;

} // namespace atlas::migrate::detail
