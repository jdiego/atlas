#pragma once

// Describes a mapping as runtime values:
//
//   describe(storage) — the schema of every table in the storage, or an error
//
// This is the only template over the mapping; the rest of atlas::migrate is
// ordinary compiled code that works on atlas::migrate::schema.
//
// describe() reports a mistake in the mapping as an error instead of throwing,
// including those that mapping_of() finds at compile time and make_storage() does
// not. It refuses to compile only what create_schema_sql() does: a generated()
// column that cannot be an identity, a foreign key to an entity that is not in the
// storage, an enum with its own postgres_codec but not its own pg_type, and an enum
// with neither a fixed underlying type nor its own postgres_codec.
//
// Column types get the name that PostgreSQL reports, so a pg_type can say FLOAT8
// for `double precision`. This works for the common types. Atlas cannot ask
// PostgreSQL about any other, so a pg_type for one must use the exact name that
// PostgreSQL reports: `bit varying(5)`, not VARBIT(5). format_type() gives it.

#include "atlas/migrate/schema.hpp"
#include "atlas/pg/error.hpp"
#include "atlas/postgres/codec.hpp"
#include "atlas/query/comparison.hpp"
#include "atlas/schema/constraints.hpp"
#include "atlas/schema/ddl.hpp"
#include "atlas/schema/storage.hpp"
#include "atlas/schema/table.hpp"
#include "atlas/schema/type_traits.hpp"
#include "atlas/schema/validation.hpp"

#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace atlas::migrate {

namespace detail {

// Errors that name the table or column, with unprintable bytes escaped.
[[nodiscard]] auto table_error(std::string_view table, std::string_view problem) -> pg::error;
[[nodiscard]] auto column_error(std::string_view table, std::string_view column, std::string_view problem) -> pg::error;
[[nodiscard]] auto reference_error(std::string_view table, std::string_view column, std::string_view referenced_table,
                                   std::optional<std::string_view> referenced_column) -> pg::error;

// Splits app.users into its schema and its name.
[[nodiscard]] auto make_table_name(std::string_view name) -> table_name;

// The name PostgreSQL reports for a type, or the same text for a type that Atlas
// does not know.
[[nodiscard]] auto reported_type_name(std::string_view sql_name) -> std::string;

// Checks what does not depend on the mapped types: names, text and tables that
// two entities share.
[[nodiscard]] auto check_schema(schema described) -> std::expected<schema, pg::error>;

// The SQL literal of a column's default, if it has one.
template <typename Column>
[[nodiscard]] auto describe_default(const Column &source) -> std::expected<std::optional<std::string>, pg::error> {
    using member_type = typename Column::member_type;
    std::expected<std::optional<std::string>, pg::error> literal;
    std::apply(
        [&](const auto &...constraint) {
            (
                [&] {
                    if constexpr (!is_default_value<decltype(constraint)>) {
                        return;
                    } else if constexpr (!postgres_parameter<atlas::detail::comparison_type_t<member_type>>) {
                        literal =
                            std::unexpected(pg::error{"a default_value() needs a postgres_codec for the column's type",
                                                      pg::errc::mapping_failure});
                    } else {
                        literal = atlas::detail::try_default_literal<member_type>(constraint);
                    }
                }(),
                ...);
        },
        source.constraints);
    return literal;
}

template <typename Column, typename Storage>
[[nodiscard]] auto describe_foreign_keys(const Column &source, std::string_view table_name, const Storage &storage)
    -> std::expected<std::vector<foreign_key_constraint>, pg::error> {
    std::vector<foreign_key_constraint> keys;
    std::optional<pg::error> failure;
    atlas::detail::for_each_referenced_member(source, storage, [&](const auto &referenced_table, auto member) {
        if (failure) {
            return;
        }
        const auto referenced = referenced_table.try_find_column(member);
        if (!referenced) {
            failure = reference_error(table_name, source.name, referenced_table.name, std::nullopt);
        } else if (!referenced->template has_constraint<primary_key_t>() &&
                   !referenced->template has_constraint<unique_t>()) {
            failure = reference_error(table_name, source.name, referenced_table.name, referenced->name);
        } else {
            keys.push_back({.columns = {std::string{source.name}},
                            .referenced_table = make_table_name(referenced_table.name),
                            .referenced_columns = {std::string{referenced->name}}});
        }
    });
    if (failure) {
        return std::unexpected(std::move(*failure));
    }
    return keys;
}

// Adds a column and its constraints to `described`.
template <typename Column, typename Storage>
[[nodiscard]] auto describe_column(const Column &source, std::string_view table_name, const Storage &storage,
                                   table &described) -> std::expected<void, pg::error> {
    using checks = atlas::detail::column_checks<Column>;
    atlas::detail::require_storable_column<Column>();

    const auto refuse = [&](std::string_view problem) {
        return std::unexpected(column_error(table_name, source.name, problem));
    };
    if constexpr (checks::is_optional_primary_key) {
        return refuse("a primary key cannot be std::optional");
    } else if constexpr (!checks::has_compatible_foreign_keys) {
        return refuse("a foreign key must have the same type as the column it references");
    } else if constexpr (checks::default_count > 1) {
        return refuse("a column has more than one default_value()");
    } else if constexpr (!checks::has_compatible_defaults) {
        return refuse("a default_value() must convert to the column's type");
    } else {
        auto default_value = describe_default(source);
        if (!default_value) {
            return refuse(default_value.error().message);
        }
        auto foreign_keys = describe_foreign_keys(source, table_name, storage);
        if (!foreign_keys) {
            return std::unexpected(std::move(foreign_keys.error()));
        }

        const std::string name{source.name};
        described.columns.push_back({.name = name,
                                     .type = reported_type_name(pg_type<typename Column::member_type>::sql_name),
                                     .not_null = atlas::detail::is_not_null_column<Column>,
                                     .identity = atlas::detail::is_identity_column<Column>,
                                     .default_value = *std::move(default_value)});
        // PostgreSQL creates no unique constraint for a primary key that is also unique.
        if constexpr (checks::is_primary_key) {
            described.primary_key = key_constraint{.columns = {name}};
        } else if constexpr (Column::template has_constraint<unique_t>()) {
            described.unique.push_back({.columns = {name}});
        }
        described.foreign_keys.append_range(*std::move(foreign_keys));
        return {};
    }
}

template <typename Table, typename Storage>
[[nodiscard]] auto describe_table(const Table &source, const Storage &storage) -> std::expected<table, pg::error> {
    if (atlas::detail::find_duplicate_column_name(source)) {
        return std::unexpected(table_error(source.name, "two columns share the same name"));
    }
    if (atlas::detail::find_duplicate_member(source)) {
        return std::unexpected(table_error(source.name, "a member is mapped to more than one column"));
    }
    if (atlas::detail::table_checks<Table>::primary_key_count > 1) {
        return std::unexpected(
            table_error(source.name, "more than one primary_key(); composite keys are not supported yet"));
    }

    table described{.name = make_table_name(source.name)};
    std::expected<void, pg::error> result;
    source.for_each_column([&](const auto &column) {
        if (result) {
            result = describe_column(column, source.name, storage, described);
        }
    });
    if (!result) {
        return std::unexpected(std::move(result.error()));
    }
    return described;
}

} // namespace detail

// Tables, columns and constraints come in the order of the storage and the mapping.
// Constraints have no names.
template <typename... Tables>
[[nodiscard]] auto describe(const storage_t<Tables...> &storage) -> std::expected<schema, pg::error> {
    schema described;
    std::optional<pg::error> failure;
    storage.for_each_table([&](const auto &source) {
        if (failure) {
            return;
        }
        auto table = detail::describe_table(source, storage);
        if (table) {
            described.tables.push_back(*std::move(table));
        } else {
            failure = std::move(table.error());
        }
    });
    if (failure) {
        return std::unexpected(std::move(*failure));
    }
    return detail::check_schema(std::move(described));
}

} // namespace atlas::migrate
