#pragma once

// Looks up a part of a schema by its name. Each function returns nullptr when there
// is none.

#include "atlas/migrate/schema.hpp"

#include <algorithm>
#include <string_view>

namespace atlas::migrate::detail {

// Works on a schema that is const and on one that is not.
[[nodiscard]] auto find_table(auto &source, const table_name &name) -> decltype(source.tables.data()) {
    const auto found = std::ranges::find(source.tables, name, &table::name);
    return found == source.tables.end() ? nullptr : &*found;
}

[[nodiscard]] auto find_column(auto &source, std::string_view name) -> decltype(source.columns.data()) {
    const auto found = std::ranges::find(source.columns, name, &column::name);
    return found == source.columns.end() ? nullptr : &*found;
}

} // namespace atlas::migrate::detail
