#pragma once

// The names of constraints (SPEC-0010, rule 30).

#include "atlas/migrate/schema.hpp"

namespace atlas::migrate::detail {

// Names every constraint of `to`, whose tables must be sorted as in a snapshot. One
// that also exists in `renamed` keeps its name, and so does a primary key that moves to
// other columns. A new one gets the name PostgreSQL would choose. `from` is the old
// schema, and `renamed` the same schema with the declared renames applied.
void name_constraints(schema &to, const schema &from, const schema &renamed);

} // namespace atlas::migrate::detail
