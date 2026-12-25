#include "names.hpp"

#include "find.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace atlas::migrate::detail {

namespace {

constexpr std::size_t max_name_bytes = 63; // NAMEDATALEN - 1

// The first bytes of text, at most `size`, without splitting a UTF-8 character.
[[nodiscard]] auto clipped(std::string_view text, std::size_t size) -> std::string_view {
    if (size >= text.size()) {
        return text;
    }
    const auto continues = [&](std::size_t index) { return (static_cast<std::uint8_t>(text[index]) & 0xC0U) == 0x80U; };
    while (size > 0 && continues(size)) {
        --size;
    }
    return text.substr(0, size);
}

// Joins the parts with underscores. If the result is too long, the longer of the
// table and the columns loses bytes first, as makeObjectName() of PostgreSQL does.
[[nodiscard]] auto object_name(std::string_view table, std::string_view columns, std::string_view label)
    -> std::string {
    const std::size_t separators = columns.empty() ? 1 : 2;
    const std::size_t available = max_name_bytes - label.size() - separators;
    auto table_size = table.size();
    auto columns_size = columns.size();
    while (table_size + columns_size > available) {
        --(table_size > columns_size ? table_size : columns_size);
    }

    std::string name{clipped(table, table_size)};
    if (!columns.empty()) {
        name += '_';
        name += clipped(columns, columns_size);
    }
    name += '_';
    name += label;
    return name;
}

[[nodiscard]] auto joined(const std::vector<std::string> &columns) -> std::string {
    std::string text;
    for (const auto &column : columns) {
        if (!text.empty()) {
            text += '_';
        }
        text += column;
    }
    return text;
}

// The names in use, each with its schema.
class name_registry {
public:
    void add_tables(const schema &source) {
        for (const auto &table : source.tables) {
            tables_.emplace(table.name.schema, table.name.name);
        }
    }

    void add_constraints(const schema &source) {
        for (const auto &table : source.tables) {
            const auto add = [&](const auto &constraint) { constraints_.emplace(table.name.schema, constraint.name); };
            if (table.primary_key) {
                add(*table.primary_key);
            }
            for (const auto &key : table.unique) {
                add(key);
            }
            for (const auto &key : table.foreign_keys) {
                add(key);
            }
        }
    }

    // A primary key and a unique constraint have an index, which cannot share its name
    // with a table.
    [[nodiscard]] auto choose_key_name(const table_name &table, std::string_view columns, std::string_view label)
        -> std::string {
        return choose(table, columns, label, true);
    }

    [[nodiscard]] auto choose_foreign_key_name(const table_name &table, std::string_view columns) -> std::string {
        return choose(table, columns, "fkey", false);
    }

private:
    using scoped_name = std::pair<std::optional<std::string>, std::string>;

    [[nodiscard]] auto choose(const table_name &table, std::string_view columns, std::string_view label, bool has_index)
        -> std::string {
        std::string numbered_label{label};
        for (std::size_t number = 1;; ++number) {
            scoped_name name{table.schema, object_name(table.name, columns, numbered_label)};
            if (!constraints_.contains(name) && !(has_index && tables_.contains(name))) {
                return constraints_.insert(std::move(name)).first->second;
            }
            numbered_label = std::string{label} + std::to_string(number);
        }
    }

    std::set<scoped_name> tables_;
    std::set<scoped_name> constraints_;
};

// Gives each constraint the name of an equal one in `old`. Two constraints of a table
// can be equal, so each old one is used once.
template <typename Constraint>
void keep_names(std::vector<Constraint> &constraints, std::vector<Constraint> old) {
    for (auto &constraint : constraints) {
        constraint.name.clear();
        const auto same = std::ranges::find_if(old, [&](Constraint candidate) {
            candidate.name.clear();
            return candidate == constraint;
        });
        if (same != old.end()) {
            constraint.name = std::move(same->name);
            old.erase(same);
        }
    }
}

} // namespace

void name_constraints(schema &to, const schema &from, const schema &renamed) {
    name_registry names;
    names.add_tables(from);
    names.add_tables(to);
    names.add_constraints(from);

    for (auto &table : to.tables) {
        const auto *const old = find_table(renamed, table.name);
        const migrate::table none;
        const auto &before = old != nullptr ? *old : none;
        keep_names(table.unique, before.unique);
        keep_names(table.foreign_keys, before.foreign_keys);
        if (table.primary_key) {
            table.primary_key->name =
                before.primary_key ? before.primary_key->name : names.choose_key_name(table.name, {}, "pkey");
        }
        for (auto &key : table.unique) {
            if (key.name.empty()) {
                key.name = names.choose_key_name(table.name, joined(key.columns), "key");
            }
        }
    }
    for (auto &table : to.tables) {
        for (auto &key : table.foreign_keys) {
            if (key.name.empty()) {
                key.name = names.choose_foreign_key_name(table.name, joined(key.columns));
            }
        }
    }
}

} // namespace atlas::migrate::detail
