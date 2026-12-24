#pragma once

#include "atlas/detail/baseline.hpp"

// Quotes SQL identifiers. Every generator that emits a table or column name
// (DDL, CRUD, query builder) must go through these helpers: quoting only some
// of them would make a mixed-case name refer to two different objects.

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace atlas::detail {

// Wraps one identifier in double quotes, doubling any embedded quote.
[[nodiscard]] inline auto quote_identifier(std::string_view name) -> std::string {
    std::string quoted;
    quoted.reserve(name.size() + 2);
    quoted.push_back('"');
    for (const char character : name) {
        if (character == '"') {
            quoted.push_back('"');
        }
        quoted.push_back(character);
    }
    quoted.push_back('"');
    return quoted;
}

struct table_name_parts {
    std::optional<std::string_view> schema;
    std::string_view table;
};

// Splits a possibly schema-qualified table name. A dot always separates schema
// from table, so it cannot be part of either name.
[[nodiscard]] constexpr auto split_table_name(std::string_view name) -> table_name_parts {
    const auto separator = name.find('.');
    if (separator == std::string_view::npos) {
        return {std::nullopt, name};
    }
    return {name.substr(0, separator), name.substr(separator + 1)};
}

// Quotes a possibly schema-qualified table name: app.users -> "app"."users".
[[nodiscard]] inline auto quote_table_name(std::string_view name) -> std::string {
    const auto [schema, table] = split_table_name(name);
    return schema ? quote_identifier(*schema) + "." + quote_identifier(table) : quote_identifier(table);
}

} // namespace atlas::detail
