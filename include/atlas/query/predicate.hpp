#pragma once
//
// Predicate AST nodes for the query builder.
//
// Each predicate is a plain struct with no virtual dispatch, no heap, and no
// exceptions. Nodes compose via and_/or_/not_ combinators to form a binary
// tree whose leaves are comparison expressions.
//
// The is_predicate concept detects any specialisation of the node templates
// listed here so that select_query::where() and update_query::where() can
// enforce a predicate argument at compile time.

#include "atlas/query/comparison.hpp"
#include "atlas/query/expr.hpp"
#include <initializer_list>
#include <ranges>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace atlas {

// ---------------------------------------------------------------------------
// Leaf comparison nodes
// ColRef is a column_ref<Entity, T> or, in the six comparisons, an aggregate;
// Rhs is literal<V> or column_ref.
// ---------------------------------------------------------------------------

template <typename ColRef, typename Rhs>
struct eq_expr {
    ColRef lhs;
    Rhs rhs;
};
template <typename ColRef, typename Rhs>
struct ne_expr {
    ColRef lhs;
    Rhs rhs;
};
template <typename ColRef, typename Rhs>
struct lt_expr {
    ColRef lhs;
    Rhs rhs;
};
template <typename ColRef, typename Rhs>
struct gt_expr {
    ColRef lhs;
    Rhs rhs;
};
template <typename ColRef, typename Rhs>
struct lte_expr {
    ColRef lhs;
    Rhs rhs;
};
template <typename ColRef, typename Rhs>
struct gte_expr {
    ColRef lhs;
    Rhs rhs;
};
template <typename ColRef, typename Rhs>
struct like_expr {
    ColRef lhs;
    Rhs rhs;
};

template <typename ColRef>
struct is_null_expr {
    ColRef col;
};
template <typename ColRef>
struct is_not_null_expr {
    ColRef col;
};

// Container owns its elements: in() copies whatever range it is given into a
// std::vector, so a stored query does not refer to the caller's data.
template <typename ColRef, typename Container>
struct in_expr {
    ColRef col;
    Container values;
};

// ---------------------------------------------------------------------------
// Boolean combinators
// ---------------------------------------------------------------------------

template <typename L, typename R>
struct and_expr {
    L lhs;
    R rhs;
};
template <typename L, typename R>
struct or_expr {
    L lhs;
    R rhs;
};
template <typename P>
struct not_expr {
    P inner;
};

// ---------------------------------------------------------------------------
// Concept: is_predicate
// ---------------------------------------------------------------------------

namespace detail {

template <typename T>
struct is_predicate_impl : std::false_type {};

template <typename C, typename R>
struct is_predicate_impl<eq_expr<C, R>> : std::true_type {};
template <typename C, typename R>
struct is_predicate_impl<ne_expr<C, R>> : std::true_type {};
template <typename C, typename R>
struct is_predicate_impl<lt_expr<C, R>> : std::true_type {};
template <typename C, typename R>
struct is_predicate_impl<gt_expr<C, R>> : std::true_type {};
template <typename C, typename R>
struct is_predicate_impl<lte_expr<C, R>> : std::true_type {};
template <typename C, typename R>
struct is_predicate_impl<gte_expr<C, R>> : std::true_type {};
template <typename C, typename R>
struct is_predicate_impl<like_expr<C, R>> : std::true_type {};
template <typename C>
struct is_predicate_impl<is_null_expr<C>> : std::true_type {};
template <typename C>
struct is_predicate_impl<is_not_null_expr<C>> : std::true_type {};
template <typename C, typename V>
struct is_predicate_impl<in_expr<C, V>> : std::true_type {};
template <typename L, typename R>
struct is_predicate_impl<and_expr<L, R>> : std::true_type {};
template <typename L, typename R>
struct is_predicate_impl<or_expr<L, R>> : std::true_type {};
template <typename P>
struct is_predicate_impl<not_expr<P>> : std::true_type {};

template <typename T>
struct is_comparison_predicate_impl : std::false_type {};

template <typename C, typename R>
struct is_comparison_predicate_impl<eq_expr<C, R>> : std::true_type {};
template <typename C, typename R>
struct is_comparison_predicate_impl<ne_expr<C, R>> : std::true_type {};
template <typename C, typename R>
struct is_comparison_predicate_impl<lt_expr<C, R>> : std::true_type {};
template <typename C, typename R>
struct is_comparison_predicate_impl<gt_expr<C, R>> : std::true_type {};
template <typename C, typename R>
struct is_comparison_predicate_impl<lte_expr<C, R>> : std::true_type {};
template <typename C, typename R>
struct is_comparison_predicate_impl<gte_expr<C, R>> : std::true_type {};
template <typename C, typename R>
struct is_comparison_predicate_impl<like_expr<C, R>> : std::true_type {};

template <typename V>
struct is_in_predicate_impl : std::false_type {};
template <typename C, typename V>
struct is_in_predicate_impl<in_expr<C, V>> : std::true_type {};

template <typename V>
struct is_null_check_impl : std::false_type {};

template <typename C>
struct is_null_check_impl<is_null_expr<C>> : std::true_type {};

template <typename C>
struct is_null_check_impl<is_not_null_expr<C>> : std::true_type {};


template<typename V>
struct is_not_predicate_impl : std::false_type {};

template<typename P>
struct is_not_predicate_impl<not_expr<P>> : std::true_type {};


template <typename T>
struct is_binary_logical_predicate_impl : std::false_type {};

template <typename L, typename R>
struct is_binary_logical_predicate_impl<and_expr<L, R>> : std::true_type {};

template <typename L, typename R>
struct is_binary_logical_predicate_impl<or_expr<L, R>> : std::true_type {};

// ---------------------------------------------------------------------------
// Constraint and storage of in(): each element follows the comparison rules.
template <typename Container, typename T>
concept iterable_of = std::ranges::range<Container> && comparable_with<std::ranges::range_value_t<Container>, T>;

template <typename T, typename Container>
using owned_values_t = std::vector<stored_value_t<T, std::ranges::range_value_t<std::remove_cvref_t<Container>>>>;

template <typename T, typename Container>
[[nodiscard]] constexpr auto own_values(Container &&values) -> owned_values_t<T, Container> {
    using element = std::ranges::range_value_t<std::remove_cvref_t<Container>>;
    if constexpr (std::is_same_v<std::remove_cvref_t<Container>, owned_values_t<T, Container>>) {
        return std::forward<Container>(values);
    } else {
        owned_values_t<T, Container> owned;
        for (auto &&value : values) {
            owned.push_back(store_value<T>(static_cast<element>(value)));
        }
        return owned;
    }
}

} // namespace detail

template <typename P>
concept is_predicate = detail::is_predicate_impl<std::remove_cvref_t<P>>::value;

template <typename P>
concept is_comparison_predicate = detail::is_comparison_predicate_impl<std::remove_cvref_t<P>>::value;

template <typename P>
concept is_in_predicate = detail::is_in_predicate_impl<std::remove_cvref_t<P>>::value;

template <typename P>
concept is_null_check = detail::is_null_check_impl<std::remove_cvref_t<P>>::value;

template <typename P>
concept is_not_predicate = detail::is_not_predicate_impl<std::remove_cvref_t<P>>::value;


template <typename P>
concept is_binary_logical_predicate = detail::is_binary_logical_predicate_impl<std::remove_cvref_t<P>>::value;

// ---------------------------------------------------------------------------
// Factories: eq, ne, lt, gt, lte, gte, like
// ---------------------------------------------------------------------------
// Each builds the node for "column <op> value", where value is a plain value or
// another column. comparison.hpp says which values a column accepts; anything
// else does not compile.
//
// The column is a member pointer, or a column_ref when it needs a Tag to tell
// the two sides of a self-join apart.

namespace detail {

// The node for "lhs <op> value", where the value follows the rules of a column
// whose C++ type is Compared.
template <template <typename, typename> typename Expr, typename Compared, typename Lhs, typename V>
[[nodiscard]] constexpr auto compare_as(Lhs lhs, V &&val) {
    using Rhs = decltype(make_operand<Compared>(std::forward<V>(val)));
    return Expr<Lhs, Rhs>{lhs, make_operand<Compared>(std::forward<V>(val))};
}

template <template <typename, typename> typename Expr, typename E, typename T, typename Tag, typename V>
[[nodiscard]] constexpr auto compare(atlas::column_ref<E, T, Tag> col, V &&val) {
    return compare_as<Expr, T>(col, std::forward<V>(val));
}

} // namespace detail

// col = val
template <typename Entity, typename T, typename V>
[[nodiscard]] constexpr auto eq(T Entity::*col, V &&val) {
    if constexpr (is_column_ref<V>) {
        using Rhs = std::remove_cvref_t<V>;
        static_assert(!std::is_same_v<typename Rhs::entity_type, Entity> || std::is_void_v<typename Rhs::tag_type>,
                      "Self-join detected: use col<Tag>() on both sides");
    }
    return detail::compare<eq_expr>(atlas::col(col), std::forward<V>(val));
}

template <typename E, typename T, typename Tag, typename V>
[[nodiscard]] constexpr auto eq(column_ref<E, T, Tag> col, V &&val) {
    return detail::compare<eq_expr>(col, std::forward<V>(val));
}

// col != val
template <typename Entity, typename T, typename V>
[[nodiscard]] constexpr auto ne(T Entity::*col, V &&val) {
    return detail::compare<ne_expr>(atlas::col(col), std::forward<V>(val));
}

template <typename E, typename T, typename Tag, typename V>
[[nodiscard]] constexpr auto ne(column_ref<E, T, Tag> col, V &&val) {
    return detail::compare<ne_expr>(col, std::forward<V>(val));
}

// col < val
template <typename Entity, typename T, typename V>
[[nodiscard]] constexpr auto lt(T Entity::*col, V &&val) {
    return detail::compare<lt_expr>(atlas::col(col), std::forward<V>(val));
}

template <typename E, typename T, typename Tag, typename V>
[[nodiscard]] constexpr auto lt(column_ref<E, T, Tag> col, V &&val) {
    return detail::compare<lt_expr>(col, std::forward<V>(val));
}

// col > val
template <typename Entity, typename T, typename V>
[[nodiscard]] constexpr auto gt(T Entity::*col, V &&val) {
    return detail::compare<gt_expr>(atlas::col(col), std::forward<V>(val));
}

template <typename E, typename T, typename Tag, typename V>
[[nodiscard]] constexpr auto gt(column_ref<E, T, Tag> col, V &&val) {
    return detail::compare<gt_expr>(col, std::forward<V>(val));
}

// col <= val
template <typename Entity, typename T, typename V>
[[nodiscard]] constexpr auto lte(T Entity::*col, V &&val) {
    return detail::compare<lte_expr>(atlas::col(col), std::forward<V>(val));
}

template <typename E, typename T, typename Tag, typename V>
[[nodiscard]] constexpr auto lte(column_ref<E, T, Tag> col, V &&val) {
    return detail::compare<lte_expr>(col, std::forward<V>(val));
}

// col >= val
template <typename Entity, typename T, typename V>
[[nodiscard]] constexpr auto gte(T Entity::*col, V &&val) {
    return detail::compare<gte_expr>(atlas::col(col), std::forward<V>(val));
}

template <typename E, typename T, typename Tag, typename V>
[[nodiscard]] constexpr auto gte(column_ref<E, T, Tag> col, V &&val) {
    return detail::compare<gte_expr>(col, std::forward<V>(val));
}

// col LIKE val. The pattern is text, whatever type the column maps to, and is
// sent as a parameter: do not quote it.
template <typename E, typename T, typename Tag, typename V>
[[nodiscard]] constexpr auto like(column_ref<E, T, Tag> col, V &&val) {
    static_assert(detail::is_text_column<T>(), "like() requires a text column");
    if constexpr (detail::is_text_column<T>()) {
        using Operand = std::remove_cvref_t<V>;
        // Another column keeps the same-type rule; a pattern is always text.
        using Compared = std::conditional_t<std::is_member_object_pointer_v<Operand> || is_column_ref<Operand>, T, std::string>;
        using Rhs = decltype(detail::make_operand<Compared>(std::forward<V>(val)));
        return like_expr<column_ref<E, T, Tag>, Rhs>{col, detail::make_operand<Compared>(std::forward<V>(val))};
    }
}

template <typename Entity, typename T, typename V>
[[nodiscard]] constexpr auto like(T Entity::*col, V &&val) {
    return like(atlas::col(col), std::forward<V>(val));
}

// ---------------------------------------------------------------------------
// Factory: is_null
// ---------------------------------------------------------------------------

template <typename Entity, typename T>
constexpr auto is_null(T Entity::*col) -> is_null_expr<column_ref<Entity, T>> {
    /*
     * What this function does:
     *   Builds an is_null_expr node representing "col IS NULL".
     *
     * Preconditions:
     *   - col is a valid member pointer.
     *
     * Postconditions:
     *   - No parameter placeholder is emitted; IS NULL takes no bound value.
     *
     */
    return {atlas::col(col)};
}

template <typename E, typename T, typename Tag>
constexpr auto is_null(column_ref<E, T, Tag> col) -> is_null_expr<column_ref<E, T, Tag>> {
    return {col};
}

// ---------------------------------------------------------------------------
// Factory: is_not_null
// ---------------------------------------------------------------------------

template <typename Entity, typename T>
constexpr auto is_not_null(T Entity::*col) -> is_not_null_expr<column_ref<Entity, T>> {
    /*
     * What this function does:
     *   Builds an is_not_null_expr node representing "col IS NOT NULL".
     *
     */
    return {atlas::col(col)};
}

template <typename Entity, typename T, typename Tag>
constexpr auto is_not_null(column_ref<Entity, T, Tag> col) -> is_not_null_expr<column_ref<Entity, T, Tag>> {
    return {col};
}

// ---------------------------------------------------------------------------
// Factory: in
// ---------------------------------------------------------------------------

template <typename Entity, typename T, typename Container>
    requires detail::iterable_of<std::remove_cvref_t<Container>, T>
[[nodiscard]] constexpr auto in(T Entity::*col, Container &&vals) -> in_expr<column_ref<Entity, T>, detail::owned_values_t<T, Container>> {
    /*
     * What this function does:
     *   Builds an in_expr node representing "col IN ($1, $2, …)".
     *
     * Key types involved:
     *   - Container: e.g. std::vector<int32_t>; iterated by serialise_predicate
     *     to emit one "$N" placeholder per element.
     *
     * Preconditions:
     *   - Container must be range-iterable, with elements that can be
     *     compared with the column.
     *
     * Postconditions:
     *   - in_expr::values owns a copy of the elements, or the moved vector.
     *
     * Pitfalls:
     *   - An empty container must still produce valid SQL: "col IN ()" is a
     *     PostgreSQL error; the serialiser should handle this edge case.
     *
     */
    return {atlas::col(col), detail::own_values<T>(std::forward<Container>(vals))};
}

template <typename E, typename T, typename Tag, typename Container>
    requires detail::iterable_of<std::remove_cvref_t<Container>, T>
[[nodiscard]] constexpr auto in(column_ref<E, T, Tag> c, Container &&vals)
    -> in_expr<column_ref<E, T, Tag>, detail::owned_values_t<T, Container>> {
    return {c, detail::own_values<T>(std::forward<Container>(vals))};
}
// ---------------------------------------------------------------------------
// Factory: and_
// ---------------------------------------------------------------------------

template <typename L, typename R>
    requires is_predicate<L> && is_predicate<R>
constexpr auto and_(L &&lhs, R &&rhs) -> and_expr<std::remove_cvref_t<L>, std::remove_cvref_t<R>> {
    /*
     * What this function does:
     *   Combines two predicate nodes into an and_expr, producing
     *   "(lhs AND rhs)" when serialised.
     *
     * Key types involved:
     *   - L, R: any two types satisfying is_predicate.
     *
     * Preconditions:
     *   - Both l and r must be valid predicate AST nodes.
     *
     * Postconditions:
     *   - and_expr::lhs and ::rhs hold copies (or moves) of l and r.
     *
     */
    return {std::forward<L>(lhs), std::forward<R>(rhs)};
}

// ---------------------------------------------------------------------------
// Factory: or_
// ---------------------------------------------------------------------------

template <typename L, typename R>
    requires is_predicate<L> && is_predicate<R>
constexpr auto or_(L &&lhs, R &&rhs) -> or_expr<std::remove_cvref_t<L>, std::remove_cvref_t<R>> {
    /*
     * What this function does:
     *   Combines two predicate nodes into an or_expr, producing
     *   "(lhs OR rhs)" when serialised.
     */
    return {std::forward<L>(lhs), std::forward<R>(rhs)};
}

// ---------------------------------------------------------------------------
// Factory: not_
// ---------------------------------------------------------------------------

template <typename P>
    requires is_predicate<P>
constexpr auto not_(P &&predicate) -> not_expr<std::remove_cvref_t<P>> {
    /*
     * What this function does:
     *   Wraps a predicate in a not_expr, producing "NOT (inner)" when
     *   serialised.
     *
     */
    return {std::forward<P>(predicate)};
}

// ---------------------------------------------------------------------------
// Operators
// ---------------------------------------------------------------------------
// col(&User::age) >= 18 && !col(&User::email).is_null()
//
// The column is always on the left. These are overloads, so && and || do not
// short-circuit: both sides become part of the SQL.

template <typename E, typename T, typename Tag, typename V>
[[nodiscard]] constexpr auto operator==(column_ref<E, T, Tag> col, V &&val) {
    return eq(col, std::forward<V>(val));
}

template <typename E, typename T, typename Tag, typename V>
[[nodiscard]] constexpr auto operator!=(column_ref<E, T, Tag> col, V &&val) {
    return ne(col, std::forward<V>(val));
}

template <typename E, typename T, typename Tag, typename V>
[[nodiscard]] constexpr auto operator<(column_ref<E, T, Tag> col, V &&val) {
    return lt(col, std::forward<V>(val));
}

template <typename E, typename T, typename Tag, typename V>
[[nodiscard]] constexpr auto operator<=(column_ref<E, T, Tag> col, V &&val) {
    return lte(col, std::forward<V>(val));
}

template <typename E, typename T, typename Tag, typename V>
[[nodiscard]] constexpr auto operator>(column_ref<E, T, Tag> col, V &&val) {
    return gt(col, std::forward<V>(val));
}

template <typename E, typename T, typename Tag, typename V>
[[nodiscard]] constexpr auto operator>=(column_ref<E, T, Tag> col, V &&val) {
    return gte(col, std::forward<V>(val));
}

template <typename L, typename R>
    requires is_predicate<L> && is_predicate<R>
[[nodiscard]] constexpr auto operator&&(L &&lhs, R &&rhs) {
    return and_(std::forward<L>(lhs), std::forward<R>(rhs));
}

template <typename L, typename R>
    requires is_predicate<L> && is_predicate<R>
[[nodiscard]] constexpr auto operator||(L &&lhs, R &&rhs) {
    return or_(std::forward<L>(lhs), std::forward<R>(rhs));
}

template <typename P>
    requires is_predicate<P>
[[nodiscard]] constexpr auto operator!(P &&predicate) {
    return not_(std::forward<P>(predicate));
}

// ---------------------------------------------------------------------------
// Members of column_ref
// ---------------------------------------------------------------------------

template <typename Entity, typename T, typename Tag>
constexpr auto column_ref<Entity, T, Tag>::is_null() const {
    return atlas::is_null(*this);
}

template <typename Entity, typename T, typename Tag>
constexpr auto column_ref<Entity, T, Tag>::is_not_null() const {
    return atlas::is_not_null(*this);
}

template <typename Entity, typename T, typename Tag>
template <typename V>
constexpr auto column_ref<Entity, T, Tag>::like(V &&pattern) const {
    return atlas::like(*this, std::forward<V>(pattern));
}

template <typename Entity, typename T, typename Tag>
template <typename Container>
constexpr auto column_ref<Entity, T, Tag>::in(Container &&values) const {
    return atlas::in(*this, std::forward<Container>(values));
}

template <typename Entity, typename T, typename Tag>
template <typename V>
constexpr auto column_ref<Entity, T, Tag>::in(std::initializer_list<V> values) const {
    return atlas::in(*this, values);
}

namespace detail {

// The predicate a query holds after .where(added) or .having(added).
// std::monostate means it had none; otherwise both must hold, so a repeated call
// narrows the query.
template <typename Existing, typename Added>
[[nodiscard]] constexpr auto combine_predicates(Existing &&existing, Added &&added) {
    if constexpr (std::is_same_v<std::remove_cvref_t<Existing>, std::monostate>) {
        return std::remove_cvref_t<Added>(std::forward<Added>(added));
    } else {
        return and_(std::forward<Existing>(existing), std::forward<Added>(added));
    }
}

template <typename Existing, typename Added>
using combined_predicate_t = decltype(combine_predicates(std::declval<Existing>(), std::declval<Added>()));

} // namespace detail

} // namespace atlas
