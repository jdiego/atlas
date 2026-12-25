#include "checks.hpp"

#include "atlas/migrate/describe.hpp"
#include "text.hpp"

#include <cstddef>
#include <expected>
#include <format>
#include <optional>
#include <string>
#include <string_view>

namespace atlas::migrate::detail {

namespace {

// PostgreSQL cuts longer names (NAMEDATALEN - 1).
constexpr std::size_t max_name_bytes = 63;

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

} // namespace

auto name_problem(std::string_view name) -> std::optional<std::string> {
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

auto spelled_name(const table_name &name) -> std::string {
    return name.schema ? *name.schema + "." + name.name : name.name;
}

auto check_table(const table &table) -> std::expected<void, pg::error> {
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

} // namespace atlas::migrate::detail
