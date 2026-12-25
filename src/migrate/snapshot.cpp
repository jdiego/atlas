#include "atlas/migrate/snapshot.hpp"

#include "atlas/migrate/describe.hpp"
#include "checks.hpp"
#include "json.hpp"
#include "text.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <initializer_list>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace atlas::migrate {

namespace {

constexpr std::string_view format_version = "1";
constexpr std::string_view dialect_name = "postgresql";

// ---------------------------------------------------------------------------
// Checks
// ---------------------------------------------------------------------------

// ("user_id", "post_id")
[[nodiscard]] auto printable_list(const std::vector<std::string> &names) -> std::string {
    std::string text{'('};
    for (const auto &name : names) {
        text += (text.size() > 1 ? ", " : "") + detail::printable(name);
    }
    return text + ')';
}

[[nodiscard]] auto columns_problem(std::string_view constraint, const std::vector<std::string> &columns)
    -> std::optional<std::string> {
    for (const auto &column : columns) {
        if (const auto problem = detail::name_problem(column)) {
            return std::format("the name of a column of {} {}", constraint, *problem);
        }
    }
    return std::nullopt;
}

// `constraint` is how the message calls it: "its primary key".
template <typename Constraint>
[[nodiscard]] auto constraint_problem(std::string_view constraint, const Constraint &source)
    -> std::optional<std::string> {
    if (source.columns.empty()) {
        return std::format("{} has no columns", constraint);
    }
    if (const auto problem = detail::name_problem(source.name)) {
        return std::format("the name of {} {}", constraint, *problem);
    }
    return columns_problem(constraint, source.columns);
}

[[nodiscard]] auto reference_problem(std::string_view constraint, const foreign_key_constraint &source)
    -> std::optional<std::string> {
    if (source.referenced_columns.empty()) {
        return std::format("{} references no columns", constraint);
    }
    const auto &[schema, name] = source.referenced_table;
    if (schema) {
        if (const auto problem = detail::name_problem(*schema)) {
            return std::format("the name of the schema that {} references {}", constraint, *problem);
        }
    }
    if (const auto problem = detail::name_problem(name)) {
        return std::format("the name of the table that {} references {}", constraint, *problem);
    }
    return columns_problem(std::format("the table that {} references", constraint), source.referenced_columns);
}

[[nodiscard]] auto constraints_problem(const table &source) -> std::optional<std::string> {
    if (source.primary_key) {
        if (auto problem = constraint_problem("its primary key", *source.primary_key)) {
            return problem;
        }
    }
    for (const auto &unique : source.unique) {
        if (auto problem = constraint_problem("its unique constraint on " + printable_list(unique.columns), unique)) {
            return problem;
        }
    }
    for (const auto &foreign_key : source.foreign_keys) {
        const auto constraint = "its foreign key on " + printable_list(foreign_key.columns);
        if (auto problem = constraint_problem(constraint, foreign_key)) {
            return problem;
        }
        if (auto problem = reference_problem(constraint, foreign_key)) {
            return problem;
        }
    }
    return std::nullopt;
}

// What a snapshot must satisfy to be written, and so also when it is read.
[[nodiscard]] auto check_snapshot(const snapshot &source) -> std::expected<void, pg::error> {
    if (source.parent) {
        const bool is_empty = source.parent->empty();
        if (is_empty || !detail::is_utf8(*source.parent)) {
            return std::unexpected(
                pg::error{std::format("the name of the parent is {}", is_empty ? "empty" : "not valid UTF-8"),
                          pg::errc::mapping_failure});
        }
    }
    std::set<std::pair<std::optional<std::string_view>, std::string_view>> tables;
    for (const auto &table : source.contents.tables) {
        const auto name = detail::spelled_name(table.name);
        if (auto checked = detail::check_table(table); !checked) {
            return checked;
        }
        if (!tables.emplace(table.name.schema, table.name.name).second) {
            return std::unexpected(detail::table_error(name, "it appears twice"));
        }
        std::set<std::string_view> columns;
        for (const auto &column : table.columns) {
            if (!columns.insert(column.name).second) {
                return std::unexpected(detail::column_error(name, column.name, "it appears twice"));
            }
        }
        if (const auto problem = constraints_problem(table)) {
            return std::unexpected(detail::table_error(name, *problem));
        }
    }
    return {};
}

// ---------------------------------------------------------------------------
// Writing
// ---------------------------------------------------------------------------

[[nodiscard]] auto to_json(std::string_view text) -> std::string {
    std::string json{'"'};
    for (const char character : text) {
        switch (character) {
        case '"':
            json += "\\\"";
            break;
        case '\\':
            json += "\\\\";
            break;
        case '\b':
            json += "\\b";
            break;
        case '\f':
            json += "\\f";
            break;
        case '\n':
            json += "\\n";
            break;
        case '\r':
            json += "\\r";
            break;
        case '\t':
            json += "\\t";
            break;
        default:
            if (const auto byte = static_cast<std::uint8_t>(character); byte < 0x20) {
                json += std::format("\\u{:04x}", byte);
            } else {
                json.push_back(character);
            }
        }
    }
    json.push_back('"');
    return json;
}

[[nodiscard]] auto to_json(const std::vector<std::string> &names) -> std::string {
    std::string json{'['};
    for (const auto &name : names) {
        json += (json.size() > 1 ? ", " : "") + to_json(std::string_view{name});
    }
    return json + ']';
}

// "name": value
[[nodiscard]] auto field(std::string_view name, std::string_view value) -> std::string {
    return std::format("\"{}\": {}", name, value);
}

// The items between brackets, on one line.
[[nodiscard]] auto on_one_line(const std::vector<std::string> &fields) -> std::string {
    std::string json{"{ "};
    for (const auto &field : fields) {
        json += (json.size() > 2 ? ", " : "") + field;
    }
    return json + " }";
}

// The items between brackets, one on each line. `indent` is that of the line
// where the opening bracket goes.
[[nodiscard]] auto on_lines(char open, const std::vector<std::string> &items, char close, std::size_t indent)
    -> std::string {
    std::string json{open};
    for (const auto &item : items) {
        json += (json.size() > 1 ? ",\n" : "\n") + std::string(indent + 2, ' ') + item;
    }
    if (!items.empty()) {
        json += '\n' + std::string(indent, ' ');
    }
    return json + close;
}

[[nodiscard]] auto to_json(const column &source) -> std::string {
    std::vector fields{field("name", to_json(source.name)), field("type", to_json(source.type))};
    if (source.not_null) {
        fields.push_back(field("not_null", "true"));
    }
    if (source.identity) {
        fields.push_back(field("identity", to_json("by default")));
    }
    if (source.default_value) {
        fields.push_back(field("default", to_json(*source.default_value)));
    }
    return on_one_line(fields);
}

[[nodiscard]] auto to_json(const key_constraint &source) -> std::string {
    return on_one_line({field("name", to_json(source.name)), field("columns", to_json(source.columns))});
}

[[nodiscard]] auto to_json(const foreign_key_constraint &source, std::size_t indent) -> std::string {
    std::vector<std::string> references;
    if (source.referenced_table.schema) {
        references.push_back(field("schema", to_json(*source.referenced_table.schema)));
    }
    references.push_back(field("table", to_json(source.referenced_table.name)));
    references.push_back(field("columns", to_json(source.referenced_columns)));
    return on_lines('{',
                    {field("name", to_json(source.name)), field("columns", to_json(source.columns)),
                     field("references", on_one_line(references))},
                    '}', indent);
}

template <typename Item, typename ToJson>
[[nodiscard]] auto list_on_lines(const std::vector<Item> &items, std::size_t indent, ToJson item_to_json)
    -> std::string {
    return on_lines('[', items | std::views::transform(item_to_json) | std::ranges::to<std::vector<std::string>>(), ']',
                    indent);
}

[[nodiscard]] auto to_json(const table &source, std::size_t indent) -> std::string {
    const auto inner = indent + 2;
    const auto on_line = [](const auto &item) { return to_json(item); };

    std::vector<std::string> fields;
    if (source.name.schema) {
        fields.push_back(field("schema", to_json(*source.name.schema)));
    }
    fields.push_back(field("name", to_json(source.name.name)));
    fields.push_back(field("columns", list_on_lines(source.columns, inner, on_line)));
    if (source.primary_key) {
        fields.push_back(field("primary_key", to_json(*source.primary_key)));
    }
    if (!source.unique.empty()) {
        fields.push_back(field("unique", list_on_lines(source.unique, inner, on_line)));
    }
    if (!source.foreign_keys.empty()) {
        fields.push_back(field("foreign_keys", list_on_lines(source.foreign_keys, inner, [&](const auto &key) {
                                   return to_json(key, inner + 2);
                               })));
    }
    return on_lines('{', fields, '}', indent);
}

// ---------------------------------------------------------------------------
// Reading
// ---------------------------------------------------------------------------

namespace json = detail::json;

// How a message shows a value.
[[nodiscard]] auto shown(const json::value &value) -> std::string {
    switch (value.type) {
    case json::kind::string:
        return detail::printable(value.text);
    case json::kind::list:
        return "a list";
    case json::kind::object:
        return "an object";
    case json::kind::null:
    case json::kind::boolean:
    case json::kind::number:
        break;
    }
    return value.text;
}

// Turns JSON into a snapshot. It keeps only the first problem; after one, the
// functions return empty values, which read() then drops.
class snapshot_reader {
public:
    [[nodiscard]] auto read(const json::value &file) -> std::expected<snapshot, json::error> {
        if (file.type != json::kind::object) {
            fail(file, "the snapshot must be an object, not " + shown(file));
        }
        // The dialect gives the format its meaning, and the format says which fields
        // are known, so a problem with one hides those that follow from it.
        check_dialect(file);
        check_format(file);
        check_fields(file, {"format", "dialect", "parent", "tables"});
        snapshot result{.parent = read_parent(file),
                        .contents = {.tables = read_list(file, "tables", &snapshot_reader::read_table)}};
        if (problem_) {
            return std::unexpected(*std::move(problem_));
        }
        return result;
    }

private:
    void fail(const json::value &at, std::string message) {
        if (!problem_) {
            problem_ = {.line = at.line, .message = std::move(message)};
        }
    }

    void fail_type(const json::value &value, std::string_view expected) {
        const auto subject =
            value.name.empty() ? "an item of the list" : std::format("field {}", detail::printable(value.name));
        fail(value, std::format("{} must be {}, not {}", subject, expected, shown(value)));
    }

    // Reports a value of another type and returns whether it has this one.
    [[nodiscard]] auto expect(const json::value &value, json::kind type, std::string_view expected) -> bool {
        if (value.type != type) {
            fail_type(value, expected);
        }
        return value.type == type;
    }

    void check_fields(const json::value &object, std::initializer_list<std::string_view> known) {
        for (const auto &field : object.items) {
            if (!std::ranges::contains(known, field.name)) {
                fail(field, "unknown field " + detail::printable(field.name));
            }
        }
    }

    [[nodiscard]] auto require(const json::value &object, std::string_view name) -> const json::value * {
        const auto *const field = object.find(name);
        if (field == nullptr) {
            fail(object, std::format("field \"{}\" is missing", name));
        }
        return field;
    }

    [[nodiscard]] auto read_text(const json::value &value) -> std::string {
        return expect(value, json::kind::string, "a string") ? value.text : std::string{};
    }

    [[nodiscard]] auto read_text(const json::value &object, std::string_view name) -> std::string {
        const auto *const field = require(object, name);
        return field != nullptr ? read_text(*field) : std::string{};
    }

    [[nodiscard]] auto read_optional_text(const json::value &object, std::string_view name)
        -> std::optional<std::string> {
        const auto *const field = object.find(name);
        return field != nullptr ? std::optional{read_text(*field)} : std::nullopt;
    }

    template <typename Item>
    [[nodiscard]] auto read_items(const json::value &list, Item (snapshot_reader::*read_item)(const json::value &))
        -> std::vector<Item> {
        std::vector<Item> items;
        if (expect(list, json::kind::list, "a list")) {
            for (const auto &item : list.items) {
                items.push_back((this->*read_item)(item));
            }
        }
        return items;
    }

    template <typename Item>
    [[nodiscard]] auto read_list(const json::value &object, std::string_view name,
                                 Item (snapshot_reader::*read_item)(const json::value &)) -> std::vector<Item> {
        const auto *const field = require(object, name);
        return field != nullptr ? read_items(*field, read_item) : std::vector<Item>{};
    }

    template <typename Item>
    [[nodiscard]] auto read_optional_list(const json::value &object, std::string_view name,
                                          Item (snapshot_reader::*read_item)(const json::value &))
        -> std::vector<Item> {
        const auto *const field = object.find(name);
        return field != nullptr ? read_items(*field, read_item) : std::vector<Item>{};
    }

    void check_dialect(const json::value &file) {
        const auto *const field = require(file, "dialect");
        if (field == nullptr || !expect(*field, json::kind::string, "a string") || field->text == dialect_name) {
            return;
        }
        if (field->text == "mysql" || field->text == "sqlite") {
            fail(*field, std::format("it is for \"{}\", but this program is for \"{}\"", field->text, dialect_name));
        } else {
            fail(*field, "unknown dialect " + shown(*field));
        }
    }

    void check_format(const json::value &file) {
        const auto *const field = require(file, "format");
        if (field != nullptr && expect(*field, json::kind::number, "a number") && field->text != format_version) {
            fail(*field,
                 std::format("unknown format {}; this version of Atlas reads format {}", field->text, format_version));
        }
    }

    [[nodiscard]] auto read_parent(const json::value &file) -> std::optional<std::string> {
        const auto *const field = require(file, "parent");
        if (field == nullptr || field->type == json::kind::null ||
            !expect(*field, json::kind::string, "a string or null")) {
            return std::nullopt;
        }
        return field->text;
    }

    [[nodiscard]] auto read_table(const json::value &source) -> table {
        if (!expect(source, json::kind::object, "an object")) {
            return {};
        }
        check_fields(source, {"schema", "name", "columns", "primary_key", "unique", "foreign_keys"});
        const auto *const primary_key = source.find("primary_key");
        return {.name = read_table_name(source, "name"),
                .columns = read_list(source, "columns", &snapshot_reader::read_column),
                .primary_key = primary_key != nullptr ? std::optional{read_key(*primary_key)} : std::nullopt,
                .unique = read_optional_list(source, "unique", &snapshot_reader::read_key),
                .foreign_keys = read_optional_list(source, "foreign_keys", &snapshot_reader::read_foreign_key)};
    }

    // `name` is the field that holds the name of the table.
    [[nodiscard]] auto read_table_name(const json::value &source, std::string_view name) -> table_name {
        return {.schema = read_optional_text(source, "schema"), .name = read_text(source, name)};
    }

    [[nodiscard]] auto read_column(const json::value &source) -> column {
        if (!expect(source, json::kind::object, "an object")) {
            return {};
        }
        check_fields(source, {"name", "type", "not_null", "identity", "default"});
        return {.name = read_text(source, "name"),
                .type = read_text(source, "type"),
                .not_null = read_not_null(source),
                .identity = read_identity(source),
                .default_value = read_optional_text(source, "default")};
    }

    [[nodiscard]] auto read_not_null(const json::value &column) -> bool {
        const auto *const field = column.find("not_null");
        return field != nullptr && expect(*field, json::kind::boolean, "true or false") && field->text == "true";
    }

    [[nodiscard]] auto read_identity(const json::value &column) -> bool {
        const auto *const field = column.find("identity");
        if (field == nullptr || !expect(*field, json::kind::string, "a string")) {
            return false;
        }
        if (field->text != "by default") {
            fail_type(*field, "\"by default\"");
        }
        return true;
    }

    [[nodiscard]] auto read_key(const json::value &source) -> key_constraint {
        if (!expect(source, json::kind::object, "an object")) {
            return {};
        }
        check_fields(source, {"name", "columns"});
        return {.name = read_text(source, "name"),
                .columns = read_list(source, "columns", &snapshot_reader::read_text)};
    }

    [[nodiscard]] auto read_foreign_key(const json::value &source) -> foreign_key_constraint {
        if (!expect(source, json::kind::object, "an object")) {
            return {};
        }
        check_fields(source, {"name", "columns", "references"});
        foreign_key_constraint result{.name = read_text(source, "name"),
                                      .columns = read_list(source, "columns", &snapshot_reader::read_text)};
        const auto *const references = require(source, "references");
        if (references != nullptr && expect(*references, json::kind::object, "an object")) {
            check_fields(*references, {"schema", "table", "columns"});
            result.referenced_table = read_table_name(*references, "table");
            result.referenced_columns = read_list(*references, "columns", &snapshot_reader::read_text);
        }
        return result;
    }

    std::optional<json::error> problem_;
};

} // namespace

auto write_snapshot(const snapshot &source) -> std::expected<std::string, pg::error> {
    if (auto checked = check_snapshot(source); !checked) {
        return std::unexpected(std::move(checked.error()));
    }

    // std::string compares bytes as unsigned, whatever the compiler and the locale.
    auto tables = source.contents.tables;
    std::ranges::sort(tables, {}, [](const table &item) { return std::tie(item.name.schema, item.name.name); });

    return on_lines('{',
                    {field("format", format_version), field("dialect", to_json(dialect_name)),
                     field("parent", source.parent ? to_json(*source.parent) : "null"),
                     field("tables", list_on_lines(tables, 2, [](const table &item) { return to_json(item, 4); }))},
                    '}', 0) +
           '\n';
}

auto read_snapshot(std::string_view text, std::string_view file) -> std::expected<snapshot, pg::error> {
    const auto refuse = [&](std::string_view problem) {
        return std::unexpected(
            pg::error{std::format("snapshot {}{}", detail::printable(file), problem), pg::errc::decoding_failure});
    };
    const auto refuse_line = [&](const json::error &problem) {
        return refuse(std::format(", line {}: {}", problem.line, problem.message));
    };

    const auto file_value = json::parse(text);
    if (!file_value) {
        return refuse_line(file_value.error());
    }
    auto read = snapshot_reader{}.read(*file_value);
    if (!read) {
        return refuse_line(read.error());
    }
    if (const auto checked = check_snapshot(*read); !checked) {
        return refuse(": " + checked.error().message);
    }
    return *std::move(read);
}

} // namespace atlas::migrate
