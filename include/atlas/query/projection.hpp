#pragma once
//
// What the expressions of a SELECT list return, and where they come from.
//
// Everything here works on the std::tuple of expressions a query stores: its
// column_ref, aggregate and all_columns_t nodes.

#include "atlas/detail/type_utils.hpp"
#include "atlas/query/aggregate.hpp"
#include "atlas/query/comparison.hpp"
#include "atlas/query/expr.hpp"
#include "atlas/query/predicate.hpp"
#include "atlas/query/select.hpp"
#include "atlas/query/sources.hpp"
#include "atlas/schema/type_traits.hpp"

#include <concepts>
#include <cstdint>
#include <optional>
#include <tuple>
#include <type_traits>
#include <variant>

namespace atlas::detail {

// ---------------------------------------------------------------------------
// expression_result_t, selected_type_t, row_type_t
// ---------------------------------------------------------------------------

template <typename Expression>
struct expression_result {
    static_assert(always_false<Expression>, "select() accepts columns, aggregates, or all<Entity>()");
};

template <typename Entity, typename T, typename Tag>
struct expression_result<column_ref<Entity, T, Tag>> {
    using type = std::remove_cv_t<T>;
};

template <typename Source>
struct expression_result<all_columns_t<Source>> {
    using type = typename all_columns_t<Source>::entity_type;
};

template <>
struct expression_result<count_star_expr> {
    using type = std::int64_t;
};

template <typename Column>
struct expression_result<count_expr<Column>> {
    using type = std::int64_t;
};

// PostgreSQL returns NULL from the aggregates below when no row matches. A
// nullable column adds no second level: a result of NULL has one meaning.
template <typename Column>
struct expression_result<min_expr<Column>> {
    using type = std::optional<comparison_type_t<typename Column::value_type>>;
};

template <typename Column>
struct expression_result<max_expr<Column>> {
    using type = std::optional<comparison_type_t<typename Column::value_type>>;
};

template <typename Column>
struct expression_result<sum_expr<Column>> {
    using summed = comparison_type_t<typename Column::value_type>;
    using type = std::optional<std::conditional_t<std::integral<summed>, std::int64_t, summed>>;
};

template <typename Column>
struct expression_result<avg_expr<Column>> {
    using type = std::optional<double>;
};

// The C++ type of one expression.
template <typename Expression>
using expression_result_t = typename expression_result<Expression>::type;

// Whether an expression returns a column or an entity of a source whose row may
// be missing. An aggregate does not: it already covers the missing rows.
template <typename Expression, typename LeftJoined>
inline constexpr bool may_be_missing = false;

template <typename Expression, typename LeftJoined>
    requires requires { typename Expression::source_type; }
inline constexpr bool may_be_missing<Expression, LeftJoined> =
    is_source_in<typename Expression::source_type, LeftJoined>;

template <typename Expression, typename LeftJoined>
struct selected_type {
    using result = expression_result_t<Expression>;
    // A nullable column stays as it is: its NULL and a missing row look the same.
    using type = std::conditional_t<may_be_missing<Expression, LeftJoined> && !is_optional_v<result>,
                                    std::optional<result>, result>;
};

// The C++ type of one expression in a query whose sources in LeftJoined come
// from a left join.
template <typename Expression, typename LeftJoined>
using selected_type_t = typename selected_type<Expression, LeftJoined>::type;

template <typename Selected, typename LeftJoined>
struct row_type;

template <typename Expression, typename LeftJoined>
struct row_type<std::tuple<Expression>, LeftJoined> {
    using type = selected_type_t<Expression, LeftJoined>;
};

template <typename First, typename Second, typename... Rest, typename LeftJoined>
struct row_type<std::tuple<First, Second, Rest...>, LeftJoined> {
    using type = std::tuple<selected_type_t<First, LeftJoined>, selected_type_t<Second, LeftJoined>,
                            selected_type_t<Rest, LeftJoined>...>;
};

// The C++ type of a row: the value itself for one expression, a std::tuple for
// several.
template <typename Selected, typename LeftJoined = std::tuple<>>
using row_type_t = typename row_type<Selected, LeftJoined>::type;

// ---------------------------------------------------------------------------
// sole_source_t
// ---------------------------------------------------------------------------

// The source an expression reads from, or void for COUNT(*), which names none.
template <typename Expression>
struct expression_source {
    using type = void;
};

template <typename Expression>
    requires requires { typename Expression::source_type; }
struct expression_source<Expression> {
    using type = typename Expression::source_type;
};

template <typename Expression>
    requires requires { typename decltype(Expression::col)::source_type; }
struct expression_source<Expression> {
    using type = typename decltype(Expression::col)::source_type;
};

// The first source among Sources that is not void.
template <typename... Sources>
struct first_source {
    using type = void;
};

template <typename First, typename... Rest>
struct first_source<First, Rest...> {
    using type = First;
};

template <typename... Rest>
struct first_source<void, Rest...> : first_source<Rest...> {};

template <typename Selected>
struct sole_source;

template <typename... Expressions>
struct sole_source<std::tuple<Expressions...>> {
    using first = typename first_source<typename expression_source<Expressions>::type...>::type;

    template <typename Source>
    static constexpr bool agrees = std::is_void_v<Source> || std::same_as<Source, first>;

    using type = std::conditional_t<(agrees<typename expression_source<Expressions>::type> && ...), first, void>;
};

// The one source every expression names, or void when they name none or several.
// COUNT(*) follows the others. The source keeps its tag.
template <typename Selected>
using sole_source_t = typename sole_source<Selected>::type;

// ---------------------------------------------------------------------------
// mixes_aggregates_v
// ---------------------------------------------------------------------------

template <typename Selected>
struct mixes_aggregates;

template <typename... Expressions>
struct mixes_aggregates<std::tuple<Expressions...>>
    : std::bool_constant<(is_aggregate<Expressions> || ...) && !(is_aggregate<Expressions> && ...)> {};

// True when an aggregate is selected with something that is not one, which
// PostgreSQL accepts only with GROUP BY.
template <typename Selected>
inline constexpr bool mixes_aggregates_v = mixes_aggregates<Selected>::value;

// ---------------------------------------------------------------------------
// returns_compared_columns
// ---------------------------------------------------------------------------

// Whether an expression returns a column as it is. An aggregate does not: SUM of
// a smallint and of an integer are both bigint, so its type would not show that
// the column's changed.
template <typename Expression, typename Column>
[[nodiscard]] constexpr auto returns_column(const Expression &expression, const Column &column) -> bool {
    if constexpr (is_all_columns_v<Expression>) {
        return std::same_as<typename Expression::source_type, typename Column::source_type>;
    } else if constexpr (std::same_as<Expression, Column>) {
        return expression.ptr == column.ptr;
    } else {
        return false;
    }
}

template <typename Selected, typename Predicate>
[[nodiscard]] constexpr auto returns_columns_of(const Selected &selected, const Predicate &predicate) -> bool {
    static_assert(is_predicate<Predicate>, "returns_columns_of: unsupported predicate type");

    const auto returned = [&selected](const auto &column) {
        return std::apply([&column](const auto &...expressions) { return (returns_column(expressions, column) || ...); },
                          selected);
    };

    if constexpr (is_comparison_predicate<Predicate>) {
        // Comparing two columns sends no parameter.
        return is_column_ref<decltype(predicate.rhs)> || returned(predicate.lhs);
    } else if constexpr (is_null_check<Predicate>) {
        return true;
    } else if constexpr (is_in_predicate<Predicate>) {
        return returned(predicate.col);
    } else if constexpr (is_binary_logical_predicate<Predicate>) {
        return returns_columns_of(selected, predicate.lhs) && returns_columns_of(selected, predicate.rhs);
    } else if constexpr (is_not_predicate<Predicate>) {
        return returns_columns_of(selected, predicate.inner);
    } else {
        static_assert(always_false<Predicate>, "returns_columns_of: unhandled predicate type");
    }
}

// Whether a query returns every column that a parameter is compared with, in
// where() or in an ON predicate. Only
// then may its statement be prepared and kept: when such a column changes type,
// so does the result, and PostgreSQL rejects the statement. Otherwise it would
// convert the value to the old type without an error. LIMIT and OFFSET are not
// compared with a column.
template <typename Query>
[[nodiscard]] auto returns_compared_columns(const Query &query) -> bool {
    const auto returned_by_joins = std::apply(
        [&query](const auto &...joins) { return (returns_columns_of(query.selected, joins.on) && ...); }, query.joins);

    if constexpr (std::same_as<decltype(Query::where_pred), std::monostate>) {
        return returned_by_joins;
    } else {
        return returned_by_joins && returns_columns_of(query.selected, query.where_pred);
    }
}

} // namespace atlas::detail
