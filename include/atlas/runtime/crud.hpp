#pragma once

#include "atlas/detail/type_utils.hpp"
#include "atlas/postgres/codec.hpp"
#include "atlas/postgres/sql_command.hpp"
#include "atlas/schema/identifier.hpp"
#include "atlas/schema/mapping.hpp"
#include "atlas/schema/validation.hpp"

#include <concepts>
#include <cstddef>
#include <expected>
#include <optional>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>

namespace atlas::detail {

template<typename Table>
struct crud_table_traits;

template<typename Entity, typename... Columns>
struct crud_table_traits<table_t<Entity, Columns...>> {
    static constexpr std::size_t primary_key_count = table_checks<table_t<Entity, Columns...>>::primary_key_count;
    static constexpr std::size_t updatable_column_count =
        (std::size_t{0} + ... + ((!Columns::template has_constraint<primary_key_t>() &&
                                  !Columns::template has_constraint<generated_t>())
                                     ? 1U
                                     : 0U));
};

template<typename Table>
inline constexpr std::size_t primary_key_count_v = crud_table_traits<std::remove_cvref_t<Table>>::primary_key_count;

// The primary-key column of a table that has exactly one.
template <typename Entity, typename... Columns>
[[nodiscard]] constexpr auto primary_key_column(const table_t<Entity, Columns...> &table) noexcept -> const auto & {
    constexpr std::size_t index = [] {
        std::size_t columns_before = 0;
        (void)((Columns::template has_constraint<primary_key_t>() || (++columns_before, false)) || ...);
        return columns_before;
    }();
    return std::get<index>(table.columns);
}

[[nodiscard]] inline auto next_placeholder(const sql_parameters &parameters) -> std::string {
    return "$" + std::to_string(parameters.size() + 1);
}

template<typename Table>
[[nodiscard]] auto all_column_names(const Table &table) -> std::string {
    std::string names;
    bool first = true;
    table.for_each_column([&](const auto &column) {
        if (!first) {
            names += ", ";
        }
        names += quote_identifier(column.name);
        first = false;
    });
    return names;
}

template<typename T>
[[nodiscard]] auto append_parameter(sql_parameters &parameters, const T &value)
    -> std::expected<std::string, pg::error> {
    static_assert(postgres_parameter<T>, "mapped member type has no PostgreSQL parameter codec");
    auto encoded = encode_parameter(value);
    if (!encoded) {
        return std::unexpected(encoded.error());
    }
    const auto placeholder = next_placeholder(parameters);
    parameters.push_back(std::move(*encoded));
    return placeholder;
}

// Converts a caller's key to the mapped key type without changing its value. A
// key that wrapped around would silently find, or delete, a different row.
template<typename Member, typename Key>
[[nodiscard]] auto normalize_key(const Key &key) -> std::expected<Member, pg::error> {
    static_assert(std::convertible_to<const Key &, Member>,
                  "primary-key argument is not convertible to the mapped key type");
    if constexpr (range_checkable_integer<Key> && range_checkable_integer<Member>) {
        if (!std::in_range<Member>(key)) {
            return std::unexpected(
                pg::error{"primary-key argument is out of range for the mapped key type", pg::errc::invalid_argument});
        }
    } else if constexpr (std::is_arithmetic_v<Key> && std::is_arithmetic_v<Member>) {
        static_assert(requires { Member{key}; }, "primary-key argument would be narrowed to the mapped key type");
    }
    return static_cast<Member>(key);
}

// Binds a caller's key, and returns the condition that finds its row.
template <typename Column, typename Key>
[[nodiscard]] auto bind_primary_key(sql_parameters &parameters, const Column &column, const Key &key)
    -> std::expected<std::string, pg::error> {
    const auto normalized_key = normalize_key<typename Column::member_type>(key);
    if (!normalized_key) {
        return std::unexpected(normalized_key.error());
    }
    const auto placeholder = append_parameter(parameters, *normalized_key);
    if (!placeholder) {
        return std::unexpected(placeholder.error());
    }
    return quote_identifier(column.name) + " = " + *placeholder;
}

template<typename Entity>
[[nodiscard]] auto make_insert_command(const Entity &entity) -> std::expected<sql_command, pg::error> {
    const auto table = mapping_of<Entity>();
    sql_command command;
    std::string columns;
    std::string values;
    std::optional<pg::error> failure;
    bool first = true;

    table.for_each_column([&](const auto &column) {
        using column_type = std::remove_cvref_t<decltype(column)>;
        if constexpr (!column_type::template has_constraint<generated_t>()) {
            if (failure) {
                return;
            }
            auto placeholder = append_parameter(command.parameters, column.get(entity));
            if (!placeholder) {
                failure = placeholder.error();
                return;
            }
            if (!first) {
                columns += ", ";
                values += ", ";
            }
            columns += quote_identifier(column.name);
            values += *placeholder;
            first = false;
        }
    });

    if (failure) {
        return std::unexpected(std::move(*failure));
    }

    if (first) {
        command.sql = "INSERT INTO " + quote_table_name(table.name) + " DEFAULT VALUES";
    } else {
        command.sql = "INSERT INTO " + quote_table_name(table.name) + " (" + columns + ") VALUES (" + values + ")";
    }
    command.sql += " RETURNING " + all_column_names(table);
    return command;
}

template<typename Entity, typename Key>
[[nodiscard]] auto make_find_command(const Key &key) -> std::expected<sql_command, pg::error> {
    const auto table = mapping_of<Entity>();
    static_assert(primary_key_count_v<decltype(table)> == 1,
                  "find requires an entity mapping with exactly one primary key");

    sql_command command;
    const auto condition = bind_primary_key(command.parameters, primary_key_column(table), key);
    if (!condition) {
        return std::unexpected(condition.error());
    }
    command.sql = "SELECT " + all_column_names(table) + " FROM " + quote_table_name(table.name) + " WHERE " +
                  *condition + " LIMIT 2";
    return command;
}

template<typename Entity>
[[nodiscard]] auto make_update_command(const Entity &entity) -> std::expected<sql_command, pg::error> {
    const auto table = mapping_of<Entity>();
    using traits = crud_table_traits<std::remove_cvref_t<decltype(table)>>;
    static_assert(traits::primary_key_count == 1,
                  "update requires an entity mapping with exactly one primary key");
    static_assert(traits::updatable_column_count > 0,
                  "update requires at least one non-primary, non-generated column");

    sql_command command;
    std::optional<pg::error> failure;
    std::string assignments;
    sql_parameter primary_key_parameter;
    bool first = true;

    table.for_each_column([&](const auto &column) {
        using column_type = std::remove_cvref_t<decltype(column)>;
        if (failure) {
            return;
        }
        if constexpr (column_type::template has_constraint<primary_key_t>()) {
            auto encoded = encode_parameter(column.get(entity));
            if (!encoded) {
                failure = encoded.error();
                return;
            }
            primary_key_parameter = std::move(*encoded);
        } else if constexpr (!column_type::template has_constraint<generated_t>()) {
            auto placeholder = append_parameter(command.parameters, column.get(entity));
            if (!placeholder) {
                failure = placeholder.error();
                return;
            }
            if (!first) {
                assignments += ", ";
            }
            assignments += quote_identifier(column.name);
            assignments += " = ";
            assignments += *placeholder;
            first = false;
        }
    });

    if (failure) {
        return std::unexpected(std::move(*failure));
    }
    // The key is encoded in its turn, so that the first value that fails is reported,
    // but the statement uses it last.
    command.parameters.push_back(std::move(primary_key_parameter));
    // Returning the columns makes PostgreSQL reject a prepared statement whose
    // parameters still have the types these columns had before a schema change.
    command.sql = "UPDATE " + quote_table_name(table.name) + " SET " + assignments + " WHERE " +
                  quote_identifier(primary_key_column(table).name) + " = $" +
                  std::to_string(command.parameters.size()) + " RETURNING " + all_column_names(table);
    return command;
}

template<typename Entity, typename Key>
[[nodiscard]] auto make_remove_command(const Key &key) -> std::expected<sql_command, pg::error> {
    const auto table = mapping_of<Entity>();
    static_assert(primary_key_count_v<decltype(table)> == 1,
                  "remove requires an entity mapping with exactly one primary key");

    sql_command command;
    const auto condition = bind_primary_key(command.parameters, primary_key_column(table), key);
    if (!condition) {
        return std::unexpected(condition.error());
    }
    command.sql = "DELETE FROM " + quote_table_name(table.name) + " WHERE " + *condition + " RETURNING " +
                  quote_identifier(primary_key_column(table).name);
    return command;
}

template<typename Entity>
[[nodiscard]] auto make_remove_command(const Entity &entity) -> std::expected<sql_command, pg::error> {
    const auto table = mapping_of<Entity>();
    static_assert(primary_key_count_v<decltype(table)> == 1,
                  "remove requires an entity mapping with exactly one primary key");

    return make_remove_command<Entity>(primary_key_column(table).get(entity));
}

} // namespace atlas::detail
