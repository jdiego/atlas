#include "atlas/migrate/describe.hpp"

#include "atlas/schema/identifier.hpp"

#include <algorithm>
#include <cstddef>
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
// Text
// ---------------------------------------------------------------------------

// Removes the first character from text and returns its code point, or nullopt
// when text does not start with valid UTF-8.
[[nodiscard]] auto take_code_point(std::string_view &text) -> std::optional<char32_t> {
    const auto byte_at = [&](std::size_t index) { return static_cast<std::uint8_t>(text[index]); };

    const auto first = byte_at(0);
    std::size_t length = 1;
    char32_t code_point = first;
    char32_t smallest = 0; // with this length; anything below it is overlong
    if (first >= 0xF0 && first <= 0xF7) {
        length = 4;
        code_point = first & 0x07U;
        smallest = 0x10000;
    } else if (first >= 0xE0 && first < 0xF0) {
        length = 3;
        code_point = first & 0x0FU;
        smallest = 0x800;
    } else if (first >= 0xC0 && first < 0xE0) {
        length = 2;
        code_point = first & 0x1FU;
        smallest = 0x80;
    } else if (first >= 0x80) {
        return std::nullopt;
    }
    if (text.size() < length) {
        return std::nullopt;
    }
    for (std::size_t index = 1; index < length; ++index) {
        if ((byte_at(index) & 0xC0U) != 0x80U) {
            return std::nullopt;
        }
        code_point = (code_point << 6U) | (byte_at(index) & 0x3FU);
    }
    const bool is_surrogate = code_point >= 0xD800 && code_point <= 0xDFFF;
    if (code_point < smallest || is_surrogate || code_point > 0x10FFFF) {
        return std::nullopt;
    }
    text.remove_prefix(length);
    return code_point;
}

[[nodiscard]] auto is_control(char32_t code_point) -> bool {
    return code_point < 0x20 || (code_point >= 0x7F && code_point < 0xA0);
}

[[nodiscard]] auto is_utf8(std::string_view text) -> bool {
    while (!text.empty()) {
        if (!take_code_point(text)) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] auto has_control_character(std::string_view text) -> bool {
    while (!text.empty()) {
        const auto code_point = take_code_point(text);
        if (code_point && is_control(*code_point)) {
            return true;
        }
        if (!code_point) {
            text.remove_prefix(1);
        }
    }
    return false;
}

// Puts a name from the mapping between quotes, in a form that is safe to print.
[[nodiscard]] auto printable(std::string_view name) -> std::string {
    std::string text{'"'};
    while (!name.empty()) {
        auto rest = name;
        const auto code_point = take_code_point(rest);
        const auto length = code_point ? name.size() - rest.size() : 1;
        for (const char byte : name.substr(0, length)) {
            if (code_point && !is_control(*code_point)) {
                text.push_back(byte);
            } else {
                text += std::format("\\x{:02X}", static_cast<std::uint8_t>(byte));
            }
        }
        name.remove_prefix(length);
    }
    text.push_back('"');
    return text;
}

// ---------------------------------------------------------------------------
// Names
// ---------------------------------------------------------------------------

// PostgreSQL cuts longer names (NAMEDATALEN - 1).
constexpr std::size_t max_name_bytes = 63;

// What is wrong with a schema, table or column name, if anything.
[[nodiscard]] auto name_problem(std::string_view name) -> std::optional<std::string> {
    if (name.empty()) {
        return "is empty";
    }
    if (!is_utf8(name)) {
        return "is not valid UTF-8";
    }
    if (has_control_character(name)) {
        return "contains a control character";
    }
    if (name.size() > max_name_bytes) {
        return std::format("is longer than {} bytes", max_name_bytes);
    }
    return std::nullopt;
}

// The name as the mapping spells it: app.users.
[[nodiscard]] auto spelled_name(const table_name &name) -> std::string {
    return name.schema ? *name.schema + "." + name.name : name.name;
}

[[nodiscard]] auto column_problem(const column &column) -> std::optional<std::string> {
    if (const auto problem = name_problem(column.name)) {
        return "its name " + *problem;
    }
    if (!is_utf8(column.type)) {
        return "its type is not valid UTF-8";
    }
    if (column.default_value && column.default_value->contains('\0')) {
        return "its default contains a NUL byte";
    }
    if (column.default_value && !is_utf8(*column.default_value)) {
        return "its default is not valid UTF-8";
    }
    return std::nullopt;
}

[[nodiscard]] auto check_table(const table &table) -> std::expected<void, pg::error> {
    const auto name = spelled_name(table.name);
    if (table.name.schema) {
        if (const auto problem = name_problem(*table.name.schema)) {
            return std::unexpected(table_error(name, "the name of its schema " + *problem));
        }
    }
    if (const auto problem = name_problem(table.name.name)) {
        return std::unexpected(table_error(name, "its name " + *problem));
    }
    for (const auto &column : table.columns) {
        if (const auto problem = column_problem(column)) {
            return std::unexpected(column_error(name, column.name, *problem));
        }
    }
    return {};
}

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
