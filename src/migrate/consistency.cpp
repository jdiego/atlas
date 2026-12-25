#include "consistency.hpp"

#include "atlas/migrate/describe.hpp"
#include "checks.hpp"
#include "find.hpp"
#include "text.hpp"

#include <algorithm>
#include <expected>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace atlas::migrate::detail {

namespace {

[[nodiscard]] auto repeated_column(const table &source) -> std::optional<std::string_view> {
    std::vector<std::string_view> names;
    for (const auto &column : source.columns) {
        if (std::ranges::contains(names, column.name)) {
            return column.name;
        }
        names.emplace_back(column.name);
    }
    return std::nullopt;
}

[[nodiscard]] auto columns_problem(const table &source, const std::vector<std::string> &columns)
    -> std::optional<std::string> {
    if (columns.empty()) {
        return "a constraint has no columns";
    }
    for (const auto &name : columns) {
        if (find_column(source, name) == nullptr) {
            return std::format("a constraint is on column {}, which does not exist", printable(name));
        }
    }
    return std::nullopt;
}

[[nodiscard]] auto reference_problem(const schema &source, const foreign_key_constraint &key)
    -> std::optional<std::string> {
    const auto name = printable(spelled_name(key.referenced_table));
    const auto *const referenced = find_table(source, key.referenced_table);
    if (referenced == nullptr) {
        return std::format("a foreign key references table {}, which does not exist", name);
    }
    const auto is_referenced = [&](const key_constraint &candidate) {
        return std::ranges::is_permutation(candidate.columns, key.referenced_columns);
    };
    const bool is_primary_key = referenced->primary_key && is_referenced(*referenced->primary_key);
    if (!is_primary_key && std::ranges::none_of(referenced->unique, is_referenced)) {
        return std::format("a foreign key references columns of table {} that are neither its primary key nor unique",
                           name);
    }
    if (key.columns.size() != key.referenced_columns.size()) {
        return std::format("a foreign key to table {} has a different number of columns there", name);
    }
    return std::nullopt;
}

[[nodiscard]] auto table_problem(const schema &source, const table &checked, constraint_names names)
    -> std::optional<std::string> {
    if (const auto column = repeated_column(checked)) {
        return std::format("it has two columns {}", printable(*column));
    }
    std::optional<std::string> problem;
    const auto check = [&](const auto &constraint) {
        if (problem) {
            return;
        }
        if (names == constraint_names::required) {
            if (const auto wrong = name_problem(constraint.name)) {
                problem = "the name of a constraint " + *wrong;
                return;
            }
        }
        problem = columns_problem(checked, constraint.columns);
    };
    if (checked.primary_key) {
        check(*checked.primary_key);
    }
    std::ranges::for_each(checked.unique, check);
    for (const auto &key : checked.foreign_keys) {
        check(key);
        if (!problem) {
            problem = reference_problem(source, key);
        }
    }
    return problem;
}

} // namespace

auto check_consistency(const schema &source, constraint_names names) -> std::expected<void, pg::error> {
    if (auto checked = check_schema(source); !checked) {
        return std::unexpected(std::move(checked.error()));
    }
    for (const auto &table : source.tables) {
        if (const auto problem = table_problem(source, table, names)) {
            return std::unexpected(table_error(spelled_name(table.name), *problem));
        }
    }
    return {};
}

} // namespace atlas::migrate::detail
