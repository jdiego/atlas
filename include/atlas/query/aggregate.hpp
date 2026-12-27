#pragma once
//
// Aggregate expression nodes for the query builder.
//
// Aggregate nodes are used as arguments to atlas::select() in place of
// (or alongside) plain column_ref nodes.  They carry a single ColRef and are
// recognised by the is_aggregate concept so that sql_serialize can emit the
// correct SQL function name (COUNT, SUM, AVG, MIN, MAX).
//
// count_star_expr is the only node with no ColRef; it represents COUNT(*).
//
// The comparison operators turn an aggregate into a predicate for having(), and
// asc() and desc() into a clause for order_by().

#include <concepts>
#include <cstdint>
#include <optional>
#include <type_traits>
#include <utility>

#include "atlas/detail/type_utils.hpp"
#include "atlas/query/comparison.hpp"
#include "atlas/query/expr.hpp"
#include "atlas/query/predicate.hpp"

namespace atlas {

namespace detail {

// An aggregate and the direction order_by() sorts it in.
template <typename Aggregate>
struct aggregate_order {
    Aggregate aggregate;
    bool ascending = true;
};

} // namespace detail

// ---------------------------------------------------------------------------
// Aggregate nodes
// ColRef is always column_ref<Entity, T>.
// ---------------------------------------------------------------------------

enum class aggregate_function : std::uint8_t { count, sum, avg, min, max };

template <aggregate_function Function, typename ColRef>
struct aggregate_expr {
    static constexpr aggregate_function function = Function;

    ColRef col;

    [[nodiscard]] constexpr auto asc() const -> detail::aggregate_order<aggregate_expr> {
        return {*this, true};
    }
    [[nodiscard]] constexpr auto desc() const -> detail::aggregate_order<aggregate_expr> {
        return {*this, false};
    }
};

// COUNT(*) — no column reference.
struct count_star_expr {
    [[nodiscard]] constexpr auto asc() const -> detail::aggregate_order<count_star_expr> {
        return {*this, true};
    }
    [[nodiscard]] constexpr auto desc() const -> detail::aggregate_order<count_star_expr> {
        return {*this, false};
    }
};

// ---------------------------------------------------------------------------
// Concept: is_aggregate
// ---------------------------------------------------------------------------

namespace detail {

template <typename T>
struct is_aggregate_impl : std::false_type {};

template <aggregate_function Function, typename C>
struct is_aggregate_impl<aggregate_expr<Function, C>> : std::true_type {};
template <>
struct is_aggregate_impl<count_star_expr> : std::true_type {};

// The C++ types of the columns sum() and avg() accept, nullable or not.
template <typename Column>
concept numeric_column = range_checkable_integer<comparison_type_t<Column>> ||
                         std::same_as<comparison_type_t<Column>, float> ||
                         std::same_as<comparison_type_t<Column>, double>;

} // namespace detail

template <typename A>
concept is_aggregate = detail::is_aggregate_impl<std::remove_cvref_t<A>>::value;

namespace detail {

// ---------------------------------------------------------------------------
// aggregate_result_t
// ---------------------------------------------------------------------------

template <typename Aggregate>
struct aggregate_result;

template <>
struct aggregate_result<count_star_expr> {
    using type = std::int64_t;
};

template <typename Column>
struct aggregate_result<aggregate_expr<aggregate_function::count, Column>> {
    using type = std::int64_t;
};

// PostgreSQL returns NULL from the aggregates below when no row matches. A
// nullable column adds no second level: a result of NULL has one meaning.
template <aggregate_function Function, typename Column>
    requires(Function == aggregate_function::min || Function == aggregate_function::max)
struct aggregate_result<aggregate_expr<Function, Column>> {
    using type = std::optional<comparison_type_t<typename Column::value_type>>;
};

template <typename Column>
struct aggregate_result<aggregate_expr<aggregate_function::sum, Column>> {
    using summed = comparison_type_t<typename Column::value_type>;
    using type = std::optional<std::conditional_t<std::integral<summed>, std::int64_t, summed>>;
};

template <typename Column>
struct aggregate_result<aggregate_expr<aggregate_function::avg, Column>> {
    using type = std::optional<double>;
};

// The C++ type of what an aggregate returns, which is also the type a value is
// compared with it as.
template <is_aggregate Aggregate>
using aggregate_result_t = typename aggregate_result<std::remove_cvref_t<Aggregate>>::type;

// Whether a predicate compares an aggregate. PostgreSQL accepts one in HAVING,
// where the groups are known, but not in WHERE or ON.
template <typename Node>
[[nodiscard]] consteval auto names_aggregate() -> bool {
    using node = std::remove_cvref_t<Node>;
    if constexpr (is_aggregate<node>) {
        return true;
    } else if constexpr (requires { &node::lhs, &node::rhs; }) {
        return names_aggregate<decltype(node::lhs)>() || names_aggregate<decltype(node::rhs)>();
    } else if constexpr (requires { &node::inner; }) {
        return names_aggregate<decltype(node::inner)>();
    } else {
        return false;
    }
}

} // namespace detail

// ---------------------------------------------------------------------------
// Factory: count(member_ptr) — COUNT(col)
// ---------------------------------------------------------------------------

template <typename Entity, typename T>
constexpr auto count(T Entity::*col) -> aggregate_expr<aggregate_function::count, column_ref<Entity, T>> {
    return {column_ref<Entity, T>{col}};
}

// ---------------------------------------------------------------------------
// Factory: count() — COUNT(*)
// ---------------------------------------------------------------------------

constexpr auto count() -> count_star_expr {
    return count_star_expr{};
}

// ---------------------------------------------------------------------------
// Factory: sum(member_ptr)
// ---------------------------------------------------------------------------

template <typename Entity, typename T>
constexpr auto sum(T Entity::*col) -> aggregate_expr<aggregate_function::sum, column_ref<Entity, T>> {
    static_assert(detail::numeric_column<T>, "sum() and avg() require a numeric column");
    return {column_ref<Entity, T>{col}};
}

// ---------------------------------------------------------------------------
// Factory: avg(member_ptr)
// ---------------------------------------------------------------------------

template <typename Entity, typename T>
constexpr auto avg(T Entity::*col) -> aggregate_expr<aggregate_function::avg, column_ref<Entity, T>> {
    static_assert(detail::numeric_column<T>, "sum() and avg() require a numeric column");
    return {column_ref<Entity, T>{col}};
}

// ---------------------------------------------------------------------------
// Factory: min(member_ptr)
// ---------------------------------------------------------------------------

template <typename Entity, typename T>
constexpr auto min(T Entity::*col) -> aggregate_expr<aggregate_function::min, column_ref<Entity, T>> {
    return {column_ref<Entity, T>{col}};
}

// ---------------------------------------------------------------------------
// Factory: max(member_ptr)
// ---------------------------------------------------------------------------

template <typename Entity, typename T>
constexpr auto max(T Entity::*col) -> aggregate_expr<aggregate_function::max, column_ref<Entity, T>> {
    return {column_ref<Entity, T>{col}};
}

// ---------------------------------------------------------------------------
// Tagged column_ref overloads for self-join aggregates
// ---------------------------------------------------------------------------
// Accept a pre-built column_ref (typically from col<Tag>(&E::m)) so that
// aggregates preserve the instance identity:
//   select(count(col<mgr>(&Employee::id))).from<Employee>()
//                    .inner_join<Employee, mgr>(on)
// emits "COUNT(m.id)".

template <typename E, typename T, typename Tag>
constexpr auto count(column_ref<E, T, Tag> c) -> aggregate_expr<aggregate_function::count, column_ref<E, T, Tag>> {
    return {c};
}

template <typename E, typename T, typename Tag>
constexpr auto sum(column_ref<E, T, Tag> c) -> aggregate_expr<aggregate_function::sum, column_ref<E, T, Tag>> {
    static_assert(detail::numeric_column<T>, "sum() and avg() require a numeric column");
    return {c};
}

template <typename E, typename T, typename Tag>
constexpr auto avg(column_ref<E, T, Tag> c) -> aggregate_expr<aggregate_function::avg, column_ref<E, T, Tag>> {
    static_assert(detail::numeric_column<T>, "sum() and avg() require a numeric column");
    return {c};
}

template <typename E, typename T, typename Tag>
constexpr auto min(column_ref<E, T, Tag> c) -> aggregate_expr<aggregate_function::min, column_ref<E, T, Tag>> {
    return {c};
}

template <typename E, typename T, typename Tag>
constexpr auto max(column_ref<E, T, Tag> c) -> aggregate_expr<aggregate_function::max, column_ref<E, T, Tag>> {
    return {c};
}

// ---------------------------------------------------------------------------
// Operators
// ---------------------------------------------------------------------------
// count(&Post::id) >= 5
//
// The aggregate is always on the left. A value is compared as the aggregate's
// result type, under the rules in comparison.hpp.

template <is_aggregate Aggregate, typename V>
[[nodiscard]] constexpr auto operator==(Aggregate aggregate, V &&val) {
    return detail::compare_as<comparison_op::eq, detail::aggregate_result_t<Aggregate>>(aggregate,
                                                                                        std::forward<V>(val));
}

template <is_aggregate Aggregate, typename V>
[[nodiscard]] constexpr auto operator!=(Aggregate aggregate, V &&val) {
    return detail::compare_as<comparison_op::ne, detail::aggregate_result_t<Aggregate>>(aggregate,
                                                                                        std::forward<V>(val));
}

template <is_aggregate Aggregate, typename V>
[[nodiscard]] constexpr auto operator<(Aggregate aggregate, V &&val) {
    return detail::compare_as<comparison_op::lt, detail::aggregate_result_t<Aggregate>>(aggregate,
                                                                                        std::forward<V>(val));
}

template <is_aggregate Aggregate, typename V>
[[nodiscard]] constexpr auto operator<=(Aggregate aggregate, V &&val) {
    return detail::compare_as<comparison_op::lte, detail::aggregate_result_t<Aggregate>>(aggregate,
                                                                                         std::forward<V>(val));
}

template <is_aggregate Aggregate, typename V>
[[nodiscard]] constexpr auto operator>(Aggregate aggregate, V &&val) {
    return detail::compare_as<comparison_op::gt, detail::aggregate_result_t<Aggregate>>(aggregate,
                                                                                        std::forward<V>(val));
}

template <is_aggregate Aggregate, typename V>
[[nodiscard]] constexpr auto operator>=(Aggregate aggregate, V &&val) {
    return detail::compare_as<comparison_op::gte, detail::aggregate_result_t<Aggregate>>(aggregate,
                                                                                         std::forward<V>(val));
}

} // namespace atlas
