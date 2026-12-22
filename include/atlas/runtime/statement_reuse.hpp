#pragma once

#include "atlas/detail/baseline.hpp"

#include <cstdint>

namespace atlas::detail {

// Whether a command may use the prepared statement cache. A targeted statement
// may not: it returns no columns, so after a schema change PostgreSQL could not
// tell that its parameters still have the old types, and would convert values to
// them without an error. Nor may a query that compares a value with a column it
// does not return: see returns_compared_columns().
enum class statement_reuse : std::uint8_t { cached, never };

} // namespace atlas::detail
