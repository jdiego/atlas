#pragma once

// Generates CREATE TABLE SQL from a table_t descriptor.
//
// Column clause ordering within each column definition:
//   <name> <SQL_TYPE> [IDENTITY] [NOT NULL] [PRIMARY KEY] [UNIQUE] [DEFAULT <v>] [REFERENCES ...]
//
// NOT NULL appears before PRIMARY KEY because PostgreSQL accepts both orderings
// but the canonical style puts nullability first. PRIMARY KEY implies NOT NULL
// in PostgreSQL, but we emit it explicitly for clarity and portability.
//
//   create_table_sql(table)          — one table; a foreign key is resolved
//                                      through the atlas_mapping of the entity
//                                      it references
//   create_table_sql(table, storage) — the same, resolved through storage, for
//                                      entities without an atlas_mapping
//   create_schema_sql(storage)       — every table, then every foreign key, so
//                                      the order of the tables does not matter
//
// mapping_of() checks the defaults of a table at compile time. For a table that
// did not go through it, a default that cannot be written throws
// std::invalid_argument, instead of giving SQL that means something else.

#include <cmath>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#include "atlas/pg/error.hpp"
#include "atlas/postgres/codec.hpp"
#include "atlas/query/comparison.hpp"
#include "atlas/schema/column.hpp"
#include "atlas/schema/constraints.hpp"
#include "atlas/schema/identifier.hpp"
#include "atlas/schema/mapping.hpp"
#include "atlas/schema/storage.hpp"
#include "atlas/schema/table.hpp"
#include "atlas/schema/type_traits.hpp"
#include "atlas/schema/validation.hpp"

namespace atlas {

// ---------------------------------------------------------------------------
// Internal helpers
// ---------------------------------------------------------------------------

namespace detail {

// Quotes a string literal. A backslash needs the E'' form: in a plain literal its
// meaning depends on the server's standard_conforming_strings.
[[nodiscard]] inline auto quote_literal(std::string_view text) -> std::string {
    std::string quoted;
    quoted.reserve(text.size() + 3);
    if (text.contains('\\')) {
        quoted.push_back('E');
    }
    quoted.push_back('\'');
    for (const char character : text) {
        if (character == '\'' || character == '\\') {
            quoted.push_back(character);
        }
        quoted.push_back(character);
    }
    quoted.push_back('\'');
    return quoted;
}

// Writes the default of a column of type Member. The text comes from the codec
// that binds the column's values, so a default and a parameter store the same.
template <typename Member, typename Value>
[[nodiscard]] auto try_default_literal(const default_value_t<Value> &constraint)
    -> std::expected<std::string, pg::error> {
    using target = comparison_type_t<Member>;
    static_assert(postgres_parameter<target>, "a default_value() needs a postgres_codec for the column's type");

    if (!holds_default<Member>(constraint)) {
        return std::unexpected(
            pg::error{"a default_value() is out of range for its column", pg::errc::invalid_argument});
    }
    const auto value = static_cast<target>(store_value<Member>(constraint.value));
    if constexpr (std::same_as<target, bool>) {
        return value ? "TRUE" : "FALSE";
    } else {
        const auto text = postgres_codec<target>::encode(value);
        if (!text) {
            return std::unexpected(
                pg::error{"a default_value() cannot be encoded: " + text.error().message, pg::errc::invalid_argument});
        }
        if (!*text) {
            return "NULL";
        }
        if constexpr (std::integral<target>) {
            return **text;
        } else if constexpr (std::floating_point<target>) {
            // Infinity and NaN are only valid between quotes.
            return std::isfinite(value) ? **text : quote_literal(**text);
        } else {
            return quote_literal(**text);
        }
    }
}

// As try_default_literal, for the functions that return SQL and not an error.
template <typename Member, typename Value>
[[nodiscard]] auto default_literal(const default_value_t<Value> &constraint) -> std::string {
    auto literal = try_default_literal<Member>(constraint);
    if (!literal) {
        throw std::invalid_argument{literal.error().message};
    }
    return *std::move(literal);
}

// The types PostgreSQL accepts for identity columns.
template<typename T>
inline constexpr bool is_identity_compatible =
    std::same_as<T, std::int16_t> || std::same_as<T, std::int32_t> || std::same_as<T, std::int64_t>;

// False for an enum that has its own codec but takes its column type from the
// underlying integer, which the codec may not write.
template <typename T>
[[nodiscard]] consteval auto has_matching_enum_codec() -> bool {
    if constexpr (std::is_enum_v<T>) {
        // Names the codec even for an enum with its own pg_type, because the codec
        // refuses an enum without a fixed underlying type.
        constexpr bool has_default_codec = requires { typename postgres_codec<T>::underlying_type; };
        return has_default_codec || !requires { typename pg_type<T>::underlying_type; };
    } else {
        return true;
    }
}

// Atlas never writes a generated column, so the table itself must supply the
// value: through an explicit default when there is one, else an identity.
template <typename Column>
inline constexpr bool is_identity_column =
    Column::template has_constraint<generated_t>() && column_checks<Column>::default_count == 0;

template <typename Column>
inline constexpr bool is_not_null_column =
    !is_optional_v<typename Column::member_type> || Column::template has_constraint<not_null_t>();

// Refuses to compile a column whose type cannot be what its mapping says.
template <typename Column>
consteval void require_storable_column() {
    using member_type = typename Column::member_type;
    static_assert(has_matching_enum_codec<comparison_type_t<member_type>>(),
                  "an enum with its own postgres_codec also needs its own pg_type");
    static_assert(!is_identity_column<Column> || is_identity_compatible<member_type>,
                  "a generated column without a default_value() must be a 16, 32 or 64-bit signed integer");
}

// Build a single column definition line, without its REFERENCES clause.
template <typename ColT>
std::string column_def(const ColT &col) {
    using member_type = typename ColT::member_type;
    using checks = column_checks<ColT>;

    require_storable_column<ColT>();
    static_assert(checks::default_count <= 1, "a column has more than one default_value()");
    static_assert(checks::has_compatible_defaults, "a default_value() must convert to the column's type");

    std::string line;
    line += "  ";
    line += quote_identifier(col.name);
    line += ' ';
    line += std::string(pg_type<member_type>::sql_name);

    if constexpr (is_identity_column<ColT>) {
        line += " GENERATED BY DEFAULT AS IDENTITY";
    }
    if constexpr (is_not_null_column<ColT>) {
        line += " NOT NULL";
    }

    if constexpr (ColT::template has_constraint<primary_key_t>()) {
        line += " PRIMARY KEY";
    }
    if constexpr (ColT::template has_constraint<unique_t>()) {
        line += " UNIQUE";
    }
    std::apply([&](const auto&... constraint) {
        ([&] {
            using Constraint = std::remove_cvref_t<decltype(constraint)>;
            if constexpr (is_default_value<Constraint> && checks::has_compatible_defaults) {
                line += " DEFAULT ";
                line += default_literal<member_type>(constraint);
            }
        }(), ...);
    }, col.constraints);

    return line;
}

// Finds the table of a referenced entity in its own atlas_mapping.
struct mapped_tables {
    template <typename Entity>
    [[nodiscard]] constexpr auto get_table() const {
        static_assert(mapped_entity<Entity>, "a foreign key references an entity without an atlas_mapping: "
                                             "pass a storage that registers the referenced entity");
        if constexpr (mapped_entity<Entity>) {
            return mapping_of<Entity>();
        }
    }
};

// Calls visit(table, member) for each foreign key of a column, with the table it
// references and the pointer to the member it references there.
template <typename Column, typename Tables, typename Visitor>
void for_each_referenced_member(const Column &column, const Tables &tables, Visitor visit) {
    std::apply(
        [&](const auto &...constraint) {
            (
                [&] {
                    using Constraint = std::remove_cvref_t<decltype(constraint)>;
                    if constexpr (is_references<Constraint>) {
                        const auto &table = tables.template get_table<typename Constraint::ref_entity_type>();
                        visit(table, constraint.column_ptr);
                    }
                }(),
                ...);
        },
        column.constraints);
}

// The name of the column that maps the member a foreign key references.
template <typename Table, typename MemberPtr>
[[nodiscard]] constexpr auto referenced_column_name(const Table &table, MemberPtr member) -> std::string_view {
    const auto found = table.try_find_column(member);
    if (!found) {
        throw "a foreign key references a member that its table does not map";
    }
    return found->name;
}

// Calls visit(clause) with the REFERENCES clause of each foreign key of a column.
template <typename Column, typename Tables, typename Visitor>
void for_each_reference(const Column &column, const Tables &tables, Visitor visit) {
    for_each_referenced_member(column, tables, [&](const auto &table, auto member) {
        visit("REFERENCES " + quote_table_name(table.name) + "(" +
              quote_identifier(referenced_column_name(table, member)) + ")");
    });
}

// Writes a CREATE TABLE statement that starts with `prefix`. suffix(column)
// returns the text that ends the definition of a column.
template <typename Entity, typename... Columns, typename Suffix>
[[nodiscard]] auto create_table_text(std::string_view prefix, const table_t<Entity, Columns...> &table, Suffix suffix)
    -> std::string {
    std::string sql{prefix};
    sql += quote_table_name(table.name);
    sql += " (\n";

    std::size_t written = 0;
    table.for_each_column([&](const auto &column) {
        sql += column_def(column);
        sql += suffix(column);
        if (++written < table.column_count) {
            sql += ',';
        }
        sql += '\n';
    });

    sql += ");";
    return sql;
}

template <typename Table, typename Tables>
[[nodiscard]] auto create_table_with_references(const Table &table, const Tables &tables) -> std::string {
    return create_table_text("CREATE TABLE IF NOT EXISTS ", table, [&](const auto &column) {
        std::string clauses;
        for_each_reference(column, tables, [&](const std::string &clause) { clauses += " " + clause; });
        return clauses;
    });
}

} // namespace detail

// Creates one table. The tables it references must exist already.
template <typename Entity, typename... Columns>
[[nodiscard]] std::string create_table_sql(const table_t<Entity, Columns...> &table) {
    return detail::create_table_with_references(table, detail::mapped_tables{});
}

template<typename Entity, typename... Columns, typename... Tables>
[[nodiscard]] std::string
create_table_sql(const table_t<Entity, Columns...>& table, const storage_t<Tables...>& storage)
{
    return detail::create_table_with_references(table, storage);
}

// The statements that create every table of a schema, in the order to run them.
// Foreign keys come last, so tables can be registered in any order and can
// reference each other. The statements fail if a table exists already; run them in
// one transaction to create all of the schema or none of it.
template <typename... Tables>
[[nodiscard]] auto create_schema_sql(const storage_t<Tables...> &storage) -> std::vector<std::string> {
    std::vector<std::string> statements;
    storage.for_each_table([&](const auto &table) {
        statements.push_back(
            detail::create_table_text("CREATE TABLE ", table, [](const auto &) { return std::string{}; }));
    });
    storage.for_each_table([&](const auto &table) {
        table.for_each_column([&](const auto &column) {
            detail::for_each_reference(column, storage, [&](const std::string &clause) {
                statements.push_back("ALTER TABLE " + detail::quote_table_name(table.name) + " ADD FOREIGN KEY (" +
                                     detail::quote_identifier(column.name) + ") " + clause + ";");
            });
        });
    });
    return statements;
}

} // namespace atlas
