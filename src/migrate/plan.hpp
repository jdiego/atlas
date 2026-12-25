#pragma once

// generate_migration() for the commands, which also need the changes when Atlas cannot
// write them.

#include "atlas/migrate/generate.hpp"
#include "atlas/migrate/schema.hpp"
#include "atlas/pg/error.hpp"

#include <expected>
#include <optional>

namespace atlas::migrate::detail {

struct planned_migration {
    schema before{}; // the old schema with the renames applied
    migration result{};
    std::optional<pg::error> refusal{}; // why up_sql cannot be used; the rest of `result` can
};

[[nodiscard]] auto plan_migration(const schema &from, const schema &to, const renames &declared)
    -> std::expected<planned_migration, pg::error>;

} // namespace atlas::migrate::detail
