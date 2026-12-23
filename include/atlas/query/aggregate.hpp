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
// Aggregate node templates
// ColRef is always column_ref<Entity, T>.
// ---------------------------------------------------------------------------

template <typename ColRef>
struct count_expr {
    ColRef col;

    [[nodiscard]] constexpr auto asc() const -> detail::aggregate_order<count_expr> {
        return {*this, true};
    }
    [[nodiscard]] constexpr auto desc() const -> detail::aggregate_order<count_expr> {
        return {*this, false};
    }
};
template <typename ColRef>
struct sum_expr {
    ColRef col;

    [[nodiscard]] constexpr auto asc() const -> detail::aggregate_order<sum_expr> {
        return {*this, true};
    }
    [[nodiscard]] constexpr auto desc() const -> detail::aggregate_order<sum_expr> {
        return {*this, false};
    }
};
template <typename ColRef>
struct avg_expr {
    ColRef col;

    [[nodiscard]] constexpr auto asc() const -> detail::aggregate_order<avg_expr> {
        return {*this, true};
    }
    [[nodiscard]] constexpr auto desc() const -> detail::aggregate_order<avg_expr> {
        return {*this, false};
    }
};
template <typename ColRef>
struct min_expr {
    ColRef col;

    [[nodiscard]] constexpr auto asc() const -> detail::aggregate_order<min_expr> {
        return {*this, true};
    }
    [[nodiscard]] constexpr auto desc() const -> detail::aggregate_order<min_expr> {
        return {*this, false};
    }
};
template <typename ColRef>
struct max_expr {
    ColRef col;

    [[nodiscard]] constexpr auto asc() const -> detail::aggregate_order<max_expr> {
        return {*this, true};
    }
    [[nodiscard]] constexpr auto desc() const -> detail::aggregate_order<max_expr> {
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

template <typename C>
struct is_aggregate_impl<count_expr<C>> : std::true_type {};
template <typename C>
struct is_aggregate_impl<sum_expr<C>> : std::true_type {};
template <typename C>
struct is_aggregate_impl<avg_expr<C>> : std::true_type {};
template <typename C>
struct is_aggregate_impl<min_expr<C>> : std::true_type {};
template <typename C>
struct is_aggregate_impl<max_expr<C>> : std::true_type {};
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
struct aggregate_result<count_expr<Column>> {
    using type = std::int64_t;
};

// PostgreSQL returns NULL from the aggregates below when no row matches. A
// nullable column adds no second level: a result of NULL has one meaning.
template <typename Column>
struct aggregate_result<min_expr<Column>> {
    using type = std::optional<comparison_type_t<typename Column::value_type>>;
};

template <typename Column>
struct aggregate_result<max_expr<Column>> {
    using type = std::optional<comparison_type_t<typename Column::value_type>>;
};

template <typename Column>
struct aggregate_result<sum_expr<Column>> {
    using summed = comparison_type_t<typename Column::value_type>;
    using type = std::optional<std::conditional_t<std::integral<summed>, std::int64_t, summed>>;
};

template <typename Column>
struct aggregate_result<avg_expr<Column>> {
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
constexpr auto count(T Entity::*col) -> count_expr<column_ref<Entity, T>> {
    /*
     * What this function does:
     *   Wraps a column member pointer in a count_expr, so that
     *   atlas::select(atlas::count(&User::id)) emits "COUNT(u.id)".
     *
     * Key types involved:
     *   - count_expr<ColRef>: the aggregate node (this file).
     *   - column_ref<Entity, T>: the leaf node wrapping the member pointer.
     *
     * Preconditions:
     *   - col must be a valid non-null member pointer registered in a table_t.
     *
     * Postconditions:
     *   - Returned count_expr::col.ptr == col.
     *
     * Pitfalls:
     *   - Do not confuse with count() (no args) which returns count_star_expr.
     *
     */
    return count_expr<column_ref<Entity, T>>{column_ref<Entity, T>{col}};
}

// ---------------------------------------------------------------------------
// Factory: count() — COUNT(*)
// ---------------------------------------------------------------------------

constexpr auto count() -> count_star_expr {
    /*
     * What this function does:
     *   Returns a count_star_expr, serialised as "COUNT(*)".
     *
     * Pitfalls:
     *   - This overload must resolve before the member-pointer overload;
     *     it has a distinct signature (no parameters) so overload resolution
     *     is unambiguous.
     *
     */
    return count_star_expr{};
}

// ---------------------------------------------------------------------------
// Factory: sum(member_ptr)
// ---------------------------------------------------------------------------

template <typename Entity, typename T>
constexpr auto sum(T Entity::*col) -> sum_expr<column_ref<Entity, T>> {
    /*
     * What this function does:
     *   Wraps a column in a sum_expr, emitting "SUM(tbl.col)".
     */
    static_assert(detail::numeric_column<T>, "sum() and avg() require a numeric column");
    return sum_expr<column_ref<Entity, T>>{column_ref<Entity, T>{col}};
}


// ---------------------------------------------------------------------------
// Factory: avg(member_ptr)
// ---------------------------------------------------------------------------

template <typename Entity, typename T>
constexpr auto avg(T Entity::*col) -> avg_expr<column_ref<Entity, T>> {
    /*
     * What this function does:
     *   Wraps a column in an avg_expr, emitting "AVG(tbl.col)".
     */
    static_assert(detail::numeric_column<T>, "sum() and avg() require a numeric column");
    return avg_expr<column_ref<Entity, T>>{column_ref<Entity, T>{col}};
}

// ---------------------------------------------------------------------------
// Factory: min(member_ptr)
// ---------------------------------------------------------------------------

template <typename Entity, typename T>
constexpr auto min(T Entity::*col) -> min_expr<column_ref<Entity, T>> {
    /*
     * What this function does:
     *   Wraps a column in a min_expr, emitting "MIN(tbl.col)".
     */
    return min_expr<column_ref<Entity, T>>{column_ref<Entity, T>{col}};
}

// ---------------------------------------------------------------------------
// Factory: max(member_ptr)
// ---------------------------------------------------------------------------

template <typename Entity, typename T>
constexpr auto max(T Entity::*col) -> max_expr<column_ref<Entity, T>> {
    /*
     * What this function does:
     *   Wraps a column in a max_expr, emitting "MAX(tbl.col)".
     *
     */
    return max_expr<column_ref<Entity, T>>{column_ref<Entity, T>{col}};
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
constexpr auto count(column_ref<E, T, Tag> c) -> count_expr<column_ref<E, T, Tag>> {
    return {c};
}

template <typename E, typename T, typename Tag>
constexpr auto sum(column_ref<E, T, Tag> c) -> sum_expr<column_ref<E, T, Tag>> {
    static_assert(detail::numeric_column<T>, "sum() and avg() require a numeric column");
    return {c};
}

template <typename E, typename T, typename Tag>
constexpr auto avg(column_ref<E, T, Tag> c) -> avg_expr<column_ref<E, T, Tag>> {
    static_assert(detail::numeric_column<T>, "sum() and avg() require a numeric column");
    return {c};
}

template <typename E, typename T, typename Tag>
constexpr auto min(column_ref<E, T, Tag> c) -> min_expr<column_ref<E, T, Tag>> {
    return {c};
}

template <typename E, typename T, typename Tag>
constexpr auto max(column_ref<E, T, Tag> c) -> max_expr<column_ref<E, T, Tag>> {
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
    return detail::compare_as<eq_expr, detail::aggregate_result_t<Aggregate>>(aggregate, std::forward<V>(val));
}

template <is_aggregate Aggregate, typename V>
[[nodiscard]] constexpr auto operator!=(Aggregate aggregate, V &&val) {
    return detail::compare_as<ne_expr, detail::aggregate_result_t<Aggregate>>(aggregate, std::forward<V>(val));
}

template <is_aggregate Aggregate, typename V>
[[nodiscard]] constexpr auto operator<(Aggregate aggregate, V &&val) {
    return detail::compare_as<lt_expr, detail::aggregate_result_t<Aggregate>>(aggregate, std::forward<V>(val));
}

template <is_aggregate Aggregate, typename V>
[[nodiscard]] constexpr auto operator<=(Aggregate aggregate, V &&val) {
    return detail::compare_as<lte_expr, detail::aggregate_result_t<Aggregate>>(aggregate, std::forward<V>(val));
}

template <is_aggregate Aggregate, typename V>
[[nodiscard]] constexpr auto operator>(Aggregate aggregate, V &&val) {
    return detail::compare_as<gt_expr, detail::aggregate_result_t<Aggregate>>(aggregate, std::forward<V>(val));
}

template <is_aggregate Aggregate, typename V>
[[nodiscard]] constexpr auto operator>=(Aggregate aggregate, V &&val) {
    return detail::compare_as<gte_expr, detail::aggregate_result_t<Aggregate>>(aggregate, std::forward<V>(val));
}

} // namespace atlas
