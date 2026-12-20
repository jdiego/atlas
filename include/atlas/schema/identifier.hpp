#pragma once

#include "atlas/detail/baseline.hpp"

// Quotes SQL identifiers. Every generator that emits a table or column name
// (DDL, CRUD, query builder) must go through these helpers: quoting only some
// of them would make a mixed-case name refer to two different objects.

#include <cstddef>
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

// Quotes a possibly schema-qualified table name: app.users -> "app"."users".
// A dot always separates schema from table, so it cannot be part of either name.
[[nodiscard]] inline auto quote_table_name(std::string_view name) -> std::string {
    const auto separator = name.find('.');
    if (separator == std::string_view::npos) {
        return quote_identifier(name);
    }
    return quote_identifier(name.substr(0, separator)) + "." + quote_identifier(name.substr(separator + 1));
}

} // namespace atlas::detail
