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
#include "atlas/query/select.hpp"
#include "atlas/schema/type_traits.hpp"

#include <concepts>
#include <cstdint>
#include <optional>
#include <tuple>
#include <type_traits>

namespace atlas::detail {

// ---------------------------------------------------------------------------
// expression_result_t, row_type_t
// ---------------------------------------------------------------------------

template <typename Expression>
struct expression_result {
    static_assert(always_false<Expression>, "select() accepts columns, aggregates, or all<Entity>() on its own");
};

template <typename Entity, typename T, typename Tag>
struct expression_result<column_ref<Entity, T, Tag>> {
    using type = std::remove_cv_t<T>;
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

template <typename Selected>
struct row_type;

template <typename Expression>
struct row_type<std::tuple<Expression>> {
    using type = expression_result_t<Expression>;
};

template <typename Source>
struct row_type<std::tuple<all_columns_t<Source>>> {
    using type = typename all_columns_t<Source>::entity_type;
};

template <typename First, typename Second, typename... Rest>
struct row_type<std::tuple<First, Second, Rest...>> {
    using type = std::tuple<expression_result_t<First>, expression_result_t<Second>, expression_result_t<Rest>...>;
};

// The C++ type of a row: the value itself for one expression, a std::tuple for
// several.
template <typename Selected>
using row_type_t = typename row_type<Selected>::type;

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

} // namespace atlas::detail
