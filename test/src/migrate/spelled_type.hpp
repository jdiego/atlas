#pragma once

// A C++ type whose pg_type is spelled as the template argument says, to check
// how describe() names it: spelled<"INT4"> maps to INT4.

#include "atlas/migrate/describe.hpp"

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>

namespace migrate_test {

template <std::size_t Size>
struct spelling {
    char text[Size]{};

    consteval spelling(const char (&literal)[Size]) {
        std::copy_n(literal, Size, text);
    }

    [[nodiscard]] constexpr auto view() const -> std::string_view {
        return {text, Size - 1};
    }
};

template <spelling Spelling>
struct spelled {};

template <spelling Spelling>
struct spelled_entity {
    spelled<Spelling> value{};
};

// A table with one column, of the type spelled as given.
template <spelling Spelling>
[[nodiscard]] auto spelled_storage(std::string_view table_name) {
    using entity = spelled_entity<Spelling>;
    return atlas::make_storage(atlas::make_table<entity>(table_name, atlas::make_column("value", &entity::value)));
}

// The type that describe() stores for a pg_type spelled as given.
template <spelling Spelling>
[[nodiscard]] auto described_type() -> std::string {
    const auto described = atlas::migrate::describe(spelled_storage<Spelling>("spelled"));
    if (!described) {
        return "error: " + described.error().message;
    }
    if (described->tables.size() != 1 || described->tables.front().columns.size() != 1) {
        return "error: the column is missing";
    }
    return described->tables.front().columns.front().type;
}

} // namespace migrate_test

template <migrate_test::spelling Spelling>
struct atlas::pg_type<migrate_test::spelled<Spelling>> {
    static constexpr std::string_view sql_name = Spelling.view();
    static constexpr pg_oid oid = 0;
};
