#include "atlas/migrate/describe.hpp"

#include "atlas/schema/identifier.hpp"
#include "checks.hpp"
#include "text.hpp"

#include <algorithm>
#include <cstdint>
#include <format>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>

namespace atlas::migrate::detail {

namespace {

// ---------------------------------------------------------------------------
// Types
// ---------------------------------------------------------------------------

// What a type accepts in parentheses.
enum class modifier : std::uint8_t {
    none,
    length,    // (n), or nothing
    character, // (n), and nothing means (1)
    numeric,   // (precision) or (precision,scale), or nothing
};

struct known_type {
    std::string_view spelling;
    std::string_view name;
    modifier accepts = modifier::none;
    std::string_view suffix{}; // what PostgreSQL writes after the parentheses
};

// SPEC-0010, rule 8.
constexpr known_type known_types[] = {
    {"int2", "smallint"},
    {"smallint", "smallint"},
    {"int", "integer"},
    {"int4", "integer"},
    {"integer", "integer"},
    {"int8", "bigint"},
    {"bigint", "bigint"},
    {"float4", "real"},
    {"real", "real"},
    {"float8", "double precision"},
    {"float", "double precision"},
    {"double precision", "double precision"},
    {"bool", "boolean"},
    {"boolean", "boolean"},
    {"timestamptz", "timestamp", modifier::length, " with time zone"},
    {"timestamp", "timestamp", modifier::length, " without time zone"},
    {"varchar", "character varying", modifier::length},
    {"char", "character", modifier::character},
    {"decimal", "numeric", modifier::numeric},
    {"numeric", "numeric", modifier::numeric},
    {"text", "text"},
    {"bytea", "bytea"},
    {"uuid", "uuid"},
    {"date", "date"},
    {"json", "json"},
    {"jsonb", "jsonb"},
};

// The spelling in lower case, with single spaces between words and none around
// punctuation. Only used to look a type up.
[[nodiscard]] auto normalized(std::string_view sql_name) -> std::string {
    constexpr std::string_view spaces = " \t\n\v\f\r";
    constexpr std::string_view punctuation = "(),[]";
    std::string text;
    bool after_space = false;
    for (const char character : sql_name) {
        if (spaces.contains(character)) {
            after_space = true;
            continue;
        }
        if (after_space && !text.empty() && !punctuation.contains(character) && !punctuation.contains(text.back())) {
            text.push_back(' ');
        }
        after_space = false;
        const bool is_upper = character >= 'A' && character <= 'Z';
        text.push_back(is_upper ? static_cast<char>(character - 'A' + 'a') : character);
    }
    return text;
}

[[nodiscard]] auto is_number(std::string_view text) -> bool {
    return !text.empty() && std::ranges::all_of(text, [](char digit) { return digit >= '0' && digit <= '9'; });
}

// The parentheses that PostgreSQL reports for a type written with these
// modifiers, or nullopt when the type does not accept them.
[[nodiscard]] auto reported_modifiers(modifier accepts, std::optional<std::string_view> written)
    -> std::optional<std::string> {
    if (!written) {
        return accepts == modifier::character ? "(1)" : "";
    }
    const auto comma = written->find(',');
    const auto first = written->substr(0, comma);
    if (accepts == modifier::none || !is_number(first)) {
        return std::nullopt;
    }
    if (comma == std::string_view::npos) {
        return accepts == modifier::numeric ? std::format("({},0)", first) : std::format("({})", first);
    }
    const auto scale = written->substr(comma + 1);
    if (accepts != modifier::numeric || !is_number(scale.substr(scale.starts_with('-') ? 1 : 0))) {
        return std::nullopt;
    }
    return std::format("({},{})", first, scale);
}

} // namespace

auto table_error(std::string_view table, std::string_view problem) -> pg::error {
    return pg::error{std::format("table {}: {}", printable(table), problem), pg::errc::mapping_failure};
}

auto column_error(std::string_view table, std::string_view column, std::string_view problem) -> pg::error {
    return pg::error{std::format("column {} of table {}: {}", printable(column), printable(table), problem),
                     pg::errc::mapping_failure};
}

auto reference_error(std::string_view table, std::string_view column, std::string_view referenced_table,
                     std::optional<std::string_view> referenced_column) -> pg::error {
    if (!referenced_column) {
        return column_error(
            table, column,
            std::format("its foreign key references a member that table {} does not map", printable(referenced_table)));
    }
    return column_error(
        table, column,
        std::format("its foreign key references column {} of table {}, which is neither a primary key nor unique",
                    printable(*referenced_column), printable(referenced_table)));
}

auto make_table_name(std::string_view name) -> table_name {
    const auto [schema, table] = atlas::detail::split_table_name(name);
    return {.schema = schema.transform([](std::string_view text) { return std::string{text}; }),
            .name = std::string{table}};
}

auto reported_type_name(std::string_view sql_name) -> std::string {
    const auto text = normalized(sql_name);
    std::string_view rest = text;
    const bool is_array = rest.ends_with("[]");
    if (is_array) {
        rest.remove_suffix(2);
    }

    std::optional<std::string_view> modifiers;
    const auto open = rest.find('(');
    if (open != std::string_view::npos && rest.ends_with(')')) {
        modifiers = rest.substr(open + 1, rest.size() - open - 2);
        rest = rest.substr(0, open);
    }

    const auto *const known = std::ranges::find(known_types, rest, &known_type::spelling);
    if (known == std::ranges::end(known_types)) {
        return std::string{sql_name};
    }
    const auto reported = reported_modifiers(known->accepts, modifiers);
    if (!reported) {
        return std::string{sql_name};
    }
    return std::format("{}{}{}{}", known->name, *reported, known->suffix, is_array ? "[]" : "");
}

auto check_schema(schema described) -> std::expected<schema, pg::error> {
    std::set<std::pair<std::optional<std::string_view>, std::string_view>> names;
    for (const auto &table : described.tables) {
        if (auto checked = check_table(table); !checked) {
            return std::unexpected(std::move(checked.error()));
        }
        if (!names.emplace(table.name.schema, table.name.name).second) {
            return std::unexpected(table_error(spelled_name(table.name), "two entities map to it"));
        }
    }
    return described;
}

} // namespace atlas::migrate::detail
