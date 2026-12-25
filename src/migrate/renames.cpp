#include "renames.hpp"

#include "checks.hpp"
#include "find.hpp"
#include "text.hpp"

#include <algorithm>
#include <expected>
#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace atlas::migrate::detail {

namespace {

// What is wrong with a rename, given where its two names are. Renames that were
// applied already are part of the old schema here, so one name cannot be used twice.
[[nodiscard]] auto rename_problem(bool old_in_from, bool old_in_to, bool new_in_from, bool new_in_to)
    -> std::string_view {
    if (!old_in_from) {
        return "the old name is not in the snapshot";
    }
    if (old_in_to) {
        return "the old name is still in the mapping";
    }
    if (!new_in_to) {
        return "the new name is not in the mapping";
    }
    if (new_in_from) {
        return "the new name is already in the snapshot";
    }
    return {};
}

[[nodiscard]] auto table_problem(const schema &from, const schema &to, const table_rename &rename) -> std::string_view {
    if (rename.from.schema != rename.to.schema) {
        return "a rename cannot move a table to another schema";
    }
    return rename_problem(find_table(from, rename.from) != nullptr, find_table(to, rename.from) != nullptr,
                          find_table(from, rename.to) != nullptr, find_table(to, rename.to) != nullptr);
}

[[nodiscard]] auto column_problem(const schema &from, const schema &to, const column_rename &rename)
    -> std::string_view {
    const auto *const before = find_table(from, rename.table);
    const auto *const after = find_table(to, rename.table);
    if (before == nullptr) {
        return "the table is not in the snapshot";
    }
    if (after == nullptr) {
        return "the table is not in the mapping";
    }
    return rename_problem(find_column(*before, rename.from) != nullptr, find_column(*after, rename.from) != nullptr,
                          find_column(*before, rename.to) != nullptr, find_column(*after, rename.to) != nullptr);
}

void apply(schema &target, const table_rename &rename) {
    for (auto &table : target.tables) {
        if (table.name == rename.from) {
            table.name = rename.to;
        }
        for (auto &key : table.foreign_keys) {
            if (key.referenced_table == rename.from) {
                key.referenced_table = rename.to;
            }
        }
    }
}

void apply(schema &target, const column_rename &rename) {
    const auto rename_in = [&](std::vector<std::string> &columns) {
        std::ranges::replace(columns, rename.from, rename.to);
    };
    for (auto &table : target.tables) {
        for (auto &key : table.foreign_keys) {
            if (key.referenced_table == rename.table) {
                rename_in(key.referenced_columns);
            }
        }
        if (table.name != rename.table) {
            continue;
        }
        find_column(table, rename.from)->name = rename.to;
        if (table.primary_key) {
            rename_in(table.primary_key->columns);
        }
        for (auto &key : table.unique) {
            rename_in(key.columns);
        }
        for (auto &key : table.foreign_keys) {
            rename_in(key.columns);
        }
    }
}

} // namespace

auto apply_renames(schema from, const schema &to, const renames &declared) -> std::expected<schema, pg::error> {
    for (const auto &rename : declared.tables) {
        if (const auto problem = table_problem(from, to, rename); !problem.empty()) {
            return std::unexpected(
                pg::error{std::format("cannot rename table {} to {}: {}", printable(spelled_name(rename.from)),
                                      printable(spelled_name(rename.to)), problem),
                          pg::errc::invalid_argument});
        }
        apply(from, rename);
    }
    for (const auto &rename : declared.columns) {
        if (const auto problem = column_problem(from, to, rename); !problem.empty()) {
            return std::unexpected(
                pg::error{std::format("cannot rename column {} of table {} to {}: {}", printable(rename.from),
                                      printable(spelled_name(rename.table)), printable(rename.to), problem),
                          pg::errc::invalid_argument});
        }
        apply(from, rename);
    }
    return from;
}

} // namespace atlas::migrate::detail
