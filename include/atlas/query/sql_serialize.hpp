#pragma once
//
// SQL serialisation engine for the query builder.
//
// Everything here is a template or inline, so the serialiser can be
// instantiated for any storage_t specialisation.
//
// Design rules:
//   - No libpq dependency; all output is std::string.
//   - No exceptions. A failure is recorded in serialize_context, which makes
//     to_command() return it. to_sql() has no way to report one: it marks an
//     unmapped column with "/* ERROR: ... */" and does not show a value that
//     could not be encoded.

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "atlas/pg/error.hpp"
#include "atlas/postgres/codec.hpp"
#include "atlas/postgres/sql_command.hpp"
#include "atlas/query/aggregate.hpp"
#include "atlas/query/comparison.hpp"
#include "atlas/query/expr.hpp"
#include "atlas/query/predicate.hpp"
#include "atlas/schema/identifier.hpp"
#include "atlas/schema/storage.hpp"
#include "atlas/schema/type_traits.hpp"

namespace atlas {

// ---------------------------------------------------------------------------
// serialize_context
// ---------------------------------------------------------------------------
// Accumulates the bound parameters and the first failure. Passed by reference
// through all serialize_* functions so that parameter numbering is consistent
// across the whole query.

// How a column is written: u."id" in SELECT, "id" in INSERT, UPDATE and DELETE,
// whose statements declare no table alias.
enum class column_style : std::uint8_t { qualified, bare };

namespace detail {

// Identifies a source at runtime by the address of its variable. It is not const,
// so that a linker cannot merge the variables of two sources.
template <typename Source>
inline char source_key{};

// The alias a query gave one of its sources.
struct source_alias {
    const void *source;
    std::string alias;
};

// Adds an element to an array in PostgreSQL's text form, {"a","b"}. Quoting every
// element keeps spaces, commas, braces and the word NULL as they are.
inline void append_array_element(std::string &array, const sql_parameter &element) {
    if (array.size() > 1) {
        array += ',';
    }
    if (!element) {
        array += "NULL";
        return;
    }
    array += '"';
    for (const char character : *element) {
        if (character == '"' || character == '\\') {
            array += '\\';
        }
        array += character;
    }
    array += '"';
}

} // namespace detail

struct serialize_context {
    column_style columns = column_style::qualified;
    sql_parameters params{};
    std::optional<pg::error> error{};
    // Set by a query with aliases. Without them a column uses table_alias.
    std::vector<detail::source_alias> aliases{};

    // Encodes value as the next parameter and returns its "$N" placeholder. A
    // value that cannot be encoded still takes its slot, so later placeholders
    // keep their numbers.
    template <postgres_parameter T>
    [[nodiscard]] auto bind(const T &value) -> std::string {
        return add(encode(value));
    }

    // As bind, for a value that belongs to a column whose C++ type is Column. A
    // number that the column's type cannot hold is a failure: sent as it is, it
    // would be rejected by PostgreSQL or compared as another value.
    template <typename Column, typename T>
    [[nodiscard]] auto bind_as(const T &value) -> std::string {
        return add(encode_as<Column>(value));
    }

    // As bind_as for every value of a list, sent as one array parameter. The SQL
    // is then the same whatever the length of the list.
    template <typename Column, std::ranges::range Values>
    [[nodiscard]] auto bind_array_as(const Values &values) -> std::string {
        std::string array{"{"};
        for (const auto &value : values) {
            // Named because std::vector<bool> yields a proxy, not a bool.
            detail::append_array_element(array, encode_as<Column, std::ranges::range_value_t<Values>>(value));
        }
        array += '}';
        return add(std::move(array));
    }

    // Only the first failure is kept: later ones are often its consequence.
    void fail(pg::error failure) {
        if (!error) {
            error = std::move(failure);
        }
    }

private:
    [[nodiscard]] auto add(sql_parameter parameter) -> std::string {
        params.push_back(std::move(parameter));
        return "$" + std::to_string(params.size());
    }

    // The text of value, or NULL after recording why it cannot be encoded.
    template <postgres_parameter T>
    [[nodiscard]] auto encode(const T &value) -> sql_parameter {
        auto encoded = encode_parameter(value);
        if (!encoded) {
            fail(std::move(encoded.error()));
            return std::nullopt;
        }
        return std::move(*encoded);
    }

    template <typename Column, typename T>
    [[nodiscard]] auto encode_as(const T &value) -> sql_parameter {
        using target = detail::comparison_type_t<Column>;
        if constexpr (detail::is_optional_v<T>) {
            return value ? encode_as<Column>(*value) : std::nullopt;
        } else if constexpr (detail::needs_range_check_v<T, target>) {
            if (!detail::holds_value<target>(value)) {
                fail(pg::error{"a query value is out of range for the type of its column", pg::errc::invalid_argument});
                return std::nullopt;
            }
            return encode(static_cast<target>(value));
        } else {
            static_assert(postgres_parameter<T>, "query value type has no PostgreSQL parameter codec");
            return encode(value);
        }
    }
};

// ---------------------------------------------------------------------------
// has_alias concept — detects tags carrying a static alias string
// ---------------------------------------------------------------------------
// A "tag" is any user-defined type used to disambiguate self-join instances
// in column_ref<Entity, T, Tag>. When the tag exposes a static `alias` member
// convertible to std::string_view, serialize_column_ref uses it as the SQL
// alias for that instance. Example:
//
//   struct mgr { static constexpr std::string_view alias = "m"; };
//   col<mgr>(&Employee::id)  ->  serialised as m."id"

namespace detail {

template <typename Tag>
concept has_alias = requires {
    { Tag::alias } -> std::convertible_to<std::string_view>;
};

// The alias a table prefers in a SELECT: Tag::alias when the tag carries one,
// otherwise the first letter of the table name. A name that does not start with
// an ASCII letter would not give a valid unquoted identifier, so it uses "t".
template <typename Tag>
[[nodiscard]] inline auto table_alias(std::string_view table_name) -> std::string {
    if constexpr (!std::is_void_v<Tag> && has_alias<Tag>) {
        return std::string(Tag::alias);
    } else {
        const char initial = table_name.empty() ? '\0' : table_name.front();
        if (initial >= 'A' && initial <= 'Z') {
            return std::string{static_cast<char>(initial - 'A' + 'a')};
        }
        return initial >= 'a' && initial <= 'z' ? std::string{initial} : std::string{"t"};
    }
}

// The alias of a source in the query being rendered.
template <typename Source>
[[nodiscard]] auto alias_in(const serialize_context &ctx, std::string_view table_name) -> std::string {
    for (const auto &[source, alias] : ctx.aliases) {
        if (source == &source_key<Source>) {
            return alias;
        }
    }
    return table_alias<source_tag_t<Source>>(table_name);
}

// Binds the count of a LIMIT or OFFSET, which PostgreSQL reads as a bigint.
[[nodiscard]] inline auto bind_row_count(std::size_t count, serialize_context &ctx) -> std::string {
    if (!std::in_range<std::int64_t>(count)) {
        ctx.fail(pg::error{"a limit or offset is out of range for bigint", pg::errc::invalid_argument});
        return ctx.bind(std::int64_t{0});
    }
    return ctx.bind(static_cast<std::int64_t>(count));
}

// Turns a finished rendering into a command, or into the failure it recorded.
[[nodiscard]] inline auto finish_command(std::string sql, serialize_context &&ctx)
    -> std::expected<sql_command, pg::error> {
    if (ctx.error) {
        return std::unexpected(std::move(*ctx.error));
    }
    return sql_command{std::move(sql), std::move(ctx.params)};
}

[[nodiscard]] inline auto command_parameters(std::expected<sql_command, pg::error> command)
    -> std::expected<sql_parameters, pg::error> {
    if (!command) {
        return std::unexpected(std::move(command.error()));
    }
    return std::move(command->parameters);
}

} // namespace detail

// ---------------------------------------------------------------------------
// serialize_column_ref<Entity, T, Tag, Tables...>
// ---------------------------------------------------------------------------
// Returns the SQL column name in the style ctx asks for, e.g. u."email" or
// "email". See detail::assign_aliases for how a query chooses its aliases.
//
// A member the table does not map records errc::mapping_failure in ctx.

template <typename Entity, typename T, typename Tag, typename... Tables>
[[nodiscard]] std::string serialize_column_ref(const column_ref<Entity, T, Tag> &ref, const storage_t<Tables...> &db,
                                               serialize_context &ctx) {
    const auto &table = db.template get_table<Entity>();
    const auto column = table.try_find_column(ref.ptr);
    if (!column) {
        ctx.fail(pg::error{"the query uses a member that is not mapped to a column of table " +
                               detail::quote_table_name(table.name),
                           pg::errc::mapping_failure});
        return "/* ERROR: unmapped column */";
    }
    auto name = detail::quote_identifier(column->name);
    if (ctx.columns == column_style::bare) {
        // The statement has a single table and no aliases, so a tag would be lost
        // and the column read from the row being changed.
        if constexpr (!std::is_void_v<Tag>) {
            ctx.fail(pg::error{"UPDATE and DELETE cannot use a tagged column: " + name, pg::errc::invalid_argument});
        }
        return name;
    }
    return detail::alias_in<detail::source_from_parts_t<Entity, Tag>>(ctx, table.name) + "." + name;
}

// ---------------------------------------------------------------------------
// serialize_aggregate<AggExpr, Tables...>
// ---------------------------------------------------------------------------
// Returns the SQL aggregate fragment, e.g. COUNT(u."id") or COUNT(*).

template <typename AggExpr, typename... Tables>
    requires is_aggregate<AggExpr>
[[nodiscard]] std::string serialize_aggregate(const AggExpr &agg, const storage_t<Tables...> &db,
                                              [[maybe_unused]] serialize_context &ctx) {
    if constexpr (std::is_same_v<AggExpr, count_star_expr>) {
        return "COUNT(*)";
    } else {
        constexpr auto fn_name = []() -> std::string_view {
            if constexpr (is_specialization_of<count_expr, AggExpr>) {
                return "COUNT";
            } else if constexpr (is_specialization_of<sum_expr, AggExpr>) {
                return "SUM";
            } else if constexpr (is_specialization_of<avg_expr, AggExpr>) {
                return "AVG";
            } else if constexpr (is_specialization_of<min_expr, AggExpr>) {
                return "MIN";
            } else if constexpr (is_specialization_of<max_expr, AggExpr>) {
                return "MAX";
            } else {
                static_assert(detail::always_false<AggExpr>, "serialize_aggregate: unmapped aggregate type");
            }
        }();
        return std::string(fn_name) + "(" + serialize_column_ref(agg.col, db, ctx) + ")";
    }
}

// ---------------------------------------------------------------------------
// serialize_rhs<Rhs, Tables...>
// ---------------------------------------------------------------------------
// Serialises the right-hand side of a binary predicate.
//   - literal<T>:              appends param to ctx, returns "$N" placeholder.
//   - column_ref<Entity,T>:    returns "alias.col_name" (no param appended).
// Column is the C++ type of the left-hand side, which the value must fit.

namespace detail {

template <typename Column, typename Rhs, typename Db>
inline void walk_predicate_rhs(const Rhs &rhs, const Db &db, serialize_context &ctx, std::string &sql) {
    using R = std::remove_cvref_t<Rhs>;

    if constexpr (is_literal<R>) {
        sql += ctx.template bind_as<Column>(rhs.value);
    } else if constexpr (is_column_ref<R>) {
        sql += serialize_column_ref(rhs, db, ctx);
    } else {
        static_assert(always_false<R>, "walk_predicate_rhs: unsupported RHS type in predicate");
    }
}

// The left-hand side of a comparison: a column or an aggregate.
template <typename Lhs>
struct compared_type {
    using type = typename Lhs::value_type;
};

template <is_aggregate Lhs>
struct compared_type<Lhs> {
    using type = aggregate_result_t<Lhs>;
};

template <typename Lhs, typename Db>
[[nodiscard]] auto serialize_lhs(const Lhs &lhs, const Db &db, serialize_context &ctx) -> std::string {
    if constexpr (is_aggregate<Lhs>) {
        return serialize_aggregate(lhs, db, ctx);
    } else {
        return serialize_column_ref(lhs, db, ctx);
    }
}

template <typename Predicate>
[[nodiscard]] consteval auto comparison_operator() -> std::string_view {
    if constexpr (is_specialization_of<eq_expr, Predicate>) {
        return " = ";
    } else if constexpr (is_specialization_of<ne_expr, Predicate>) {
        return " != ";
    } else if constexpr (is_specialization_of<lt_expr, Predicate>) {
        return " < ";
    } else if constexpr (is_specialization_of<gt_expr, Predicate>) {
        return " > ";
    } else if constexpr (is_specialization_of<lte_expr, Predicate>) {
        return " <= ";
    } else if constexpr (is_specialization_of<gte_expr, Predicate>) {
        return " >= ";
    } else if constexpr (is_specialization_of<like_expr, Predicate>) {
        return " LIKE ";
    } else {
        static_assert(always_false<Predicate>, "comparison_operator: unmapped comparison type");
    }
}

template <typename Predicate, typename Db>
inline void walk_predicate(const Predicate &pred, const Db &db, serialize_context &ctx, std::string &sql) {
    using Pred = std::remove_cvref_t<Predicate>;
    static_assert(is_predicate<Pred>, "walk_predicate: unsupported predicate type");

    if constexpr (is_comparison_predicate<Pred>) {
        sql += serialize_lhs(pred.lhs, db, ctx);
        sql += comparison_operator<Pred>();
        walk_predicate_rhs<typename compared_type<decltype(pred.lhs)>::type>(pred.rhs, db, ctx, sql);
    } else if constexpr (is_null_check<Pred>) {
        sql += serialize_column_ref(pred.col, db, ctx);
        sql += is_specialization_of<is_null_expr, Pred> ? " IS NULL" : " IS NOT NULL";
    } else if constexpr (is_in_predicate<Pred>) {
        sql += serialize_column_ref(pred.col, db, ctx);
        sql += " = ANY(";
        sql += ctx.template bind_array_as<typename decltype(pred.col)::value_type>(pred.values);
        sql += ")";
    } else if constexpr (is_binary_logical_predicate<Pred>) {
        sql += "(";
        walk_predicate(pred.lhs, db, ctx, sql);
        sql += is_specialization_of<and_expr, Pred> ? " AND " : " OR ";
        walk_predicate(pred.rhs, db, ctx, sql);
        sql += ")";
    } else if constexpr (is_not_predicate<Pred>) {
        sql += "NOT (";
        walk_predicate(pred.inner, db, ctx, sql);
        sql += ")";
    } else {
        static_assert(always_false<Pred>, "walk_predicate: unhandled predicate type");
    }
}

} // namespace detail

template <typename Rhs, typename... Tables>
[[nodiscard]] std::string serialize_rhs(const Rhs &rhs, const storage_t<Tables...> &db, serialize_context &ctx) {
    // Without a left-hand side there is no column type to fit, only the value's.
    std::string sql;
    if constexpr (is_literal<Rhs>) {
        detail::walk_predicate_rhs<decltype(rhs.value)>(rhs, db, ctx, sql);
    } else {
        detail::walk_predicate_rhs<void>(rhs, db, ctx, sql);
    }
    return sql;
}

// ---------------------------------------------------------------------------
// serialize_predicate<Predicate, Tables...>
// ---------------------------------------------------------------------------
// Recursively serialises a predicate AST node to a SQL fragment, updating ctx
// with bound parameters.

template <typename Predicate, typename... Tables>
[[nodiscard]] std::string serialize_predicate(const Predicate &pred, const storage_t<Tables...> &db, serialize_context &ctx) {
    std::string sql;
    detail::walk_predicate(pred, db, ctx, sql);
    return sql;
}

} // namespace atlas
