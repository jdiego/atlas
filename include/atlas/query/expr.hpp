#pragma once
//
// Compile-time expression AST leaf nodes for the query builder.
//
// Every node is a value type: no heap allocation, no virtual dispatch, and no
// inheritance. The AST is later walked by sql_serialize.hpp via a chain of
// if constexpr checks.
//
// Nodes may be created either via semantic factory helpers (e.g. col(), lit())
// or, where supported, via direct construction with CTAD.
//
// NOTE on operand<Entity>:
//   A single variant<column_ref<Entity,T>, literal<V>> cannot be expressed as a
//   simple alias because the two sides of a predicate may have different value
//   types (e.g. column_ref<User,int32_t> vs. literal<std::string>) and
//   different entity types in JOIN conditions. Each predicate node in
//   predicate.hpp therefore carries its lhs/rhs operand types directly as
//   template parameters, making the "operand" concept structural rather than
//   concrete.

#include <initializer_list>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

#include "atlas/query/source.hpp"

namespace atlas {

// ---------------------------------------------------------------------------
// Internal: order_by_clause
// ---------------------------------------------------------------------------

namespace detail {

template <typename Entity, typename T, typename Tag = void>
struct order_by_clause {
    using entity_type = Entity;
    using value_type = T;
    using tag_type = Tag;
    using source_type = source_from_parts_t<Entity, Tag>;

    T Entity::*col;
    bool ascending = true;
};

} // namespace detail

// ---------------------------------------------------------------------------
// column_ref<Entity, T>
// ---------------------------------------------------------------------------
// References a mapped column via a pointer-to-member.
// The qualified SQL name (e.g. "u.email") is resolved at serialisation time
// by looking up Entity in storage_t and then finding the column whose
// member_ptr matches ptr.
//
// Construction:
//   - Preferred semantic helper: col(&Entity::member)
//   - Also supported directly via CTAD:
//       column_ref c{&Entity::member};
//
// The members below, and the comparison operators, build predicates. They are
// defined in predicate.hpp, next to the functions they stand for.
template <typename Entity, typename T, typename Tag = void>
struct column_ref {
    using entity_type = Entity;
    using value_type = T;
    using tag_type = Tag;
    using source_type = detail::source_from_parts_t<Entity, Tag>;

    T Entity::*ptr;

    [[nodiscard]] constexpr auto is_null() const;
    [[nodiscard]] constexpr auto is_not_null() const;

    // Requires a text column.
    template <typename V>
    [[nodiscard]] constexpr auto like(V &&pattern) const;

    template <typename Container>
    [[nodiscard]] constexpr auto in(Container &&values) const;
    template <typename V>
    [[nodiscard]] constexpr auto in(std::initializer_list<V> values) const;

    // The directions order_by() accepts.
    [[nodiscard]] constexpr auto asc() const -> detail::order_by_clause<Entity, T, Tag> {
        return {ptr, true};
    }
    [[nodiscard]] constexpr auto desc() const -> detail::order_by_clause<Entity, T, Tag> {
        return {ptr, false};
    }
};

// CTAD guide for direct construction from a raw member pointer.
// Keeps direct construction aligned with the col() factory:
//   column_ref c{&User::id};   // -> column_ref<User, int, void>
// Tag defaults to void for non-self-join cases; the col<Tag>() factory
// below covers the self-join case by providing an explicit Tag type.
template <typename Entity, typename T>
column_ref(T Entity::*) -> column_ref<Entity, T, void>;

// ---------------------------------------------------------------------------
// literal<T>
// ---------------------------------------------------------------------------
// Wraps a value as a SQL parameter node.
// At serialisation time the stored value is converted to text, appended to the
// params vector, and replaced by a "$N" placeholder in the SQL fragment.
//
// The payload is stored by value, not by reference.
template <typename T>
struct literal {
    T value;
};

// CTAD guide for direct value construction.
// Mirrors the lit() factory by normalising the stored type to a plain owning
// value type with cv/ref qualifiers removed:
//   literal x{some_string};    // -> literal<std::string>
template <typename T>
literal(T) -> literal<std::remove_cvref_t<T>>;

// literal_operand_t<V>: canonical alias used in factory return types.
// Strips cv-refs so the stored type is always a plain value type.
template <typename V>
using literal_operand_t = literal<std::remove_cvref_t<V>>;


// ---------------------------------------------------------------------------
// column_eq_ref<LhsEntity, LhsT, RhsEntity, RhsT>
// ---------------------------------------------------------------------------
// Models a cross-table column equality used in JOIN ON clauses.
// e.g. eq(&Post::user_id, &User::id)
// Both sides are resolved to qualified column names at serialisation time;
// no parameter placeholder is emitted.
template <typename LhsEntity, typename LhsT, typename RhsEntity, typename RhsT>
struct column_eq_ref {
    LhsT LhsEntity::*lhs;
    RhsT RhsEntity::*rhs;
};

// ---------------------------------------------------------------------------
// Internal helpers
// ---------------------------------------------------------------------------

namespace detail {

// Maps a raw pointer-to-member type MPtr to the corresponding column_ref type.
// Used by normalize_select_col and the select() factory.
template <typename MPtr>
struct member_to_col_ref;

template <typename Entity, typename T>
struct member_to_col_ref<T Entity::*> {
    using type = column_ref<Entity, T>;
};

template <typename MPtr>
using member_to_col_ref_t = typename member_to_col_ref<MPtr>::type;

} // namespace detail

// ---------------------------------------------------------------------------
// Concepts
// ---------------------------------------------------------------------------

namespace detail {

template <typename T>
struct is_column_ref_impl : std::false_type {};
template <typename E, typename T, typename Tag>
struct is_column_ref_impl<column_ref<E, T, Tag>> : std::true_type {};

template <typename T>
struct is_literal_impl : std::false_type {};
template <typename T>
struct is_literal_impl<literal<T>> : std::true_type {};

} // namespace detail

template <typename T>
concept is_column_ref = detail::is_column_ref_impl<std::remove_cvref_t<T>>::value;

template <typename T>
concept is_literal = detail::is_literal_impl<std::remove_cvref_t<T>>::value;


// ---------------------------------------------------------------------------
// Factory: col()
// ---------------------------------------------------------------------------

template <typename Entity, typename T>
constexpr auto col(T Entity::*ptr) -> column_ref<Entity, T> {
    /*
     * Wraps a raw pointer-to-member as a column_ref node.
     *
     * This is the semantic DSL entry point for referring to a mapped column.
     * It also keeps call sites uniform when predicate builders accept either
     * raw member pointers or already-normalised column_ref nodes.
     *
     * Preconditions:
     *   - ptr is a valid pointer-to-member (possibly null, though typically not).
     *
     * Postconditions:
     *   - Returned column_ref::ptr == ptr.
     */
    return column_ref<Entity, T>{ptr};
}

// ---------------------------------------------------------------------------
// Factory: col<Tag>() — tagged column_ref for self-join
// ---------------------------------------------------------------------------
// Usage:
//   struct mgr { static constexpr std::string_view alias = "m"; };
//   col<mgr>(&Employee::id)  // -> column_ref<Employee, int, mgr>
//
// The Tag is a user-defined empty type that carries instance identity
// through the AST. Serialisation uses Tag::alias if defined, otherwise
// the first letter of the table name, numbered when another source has it.
template <typename Tag, typename Entity, typename T>
    requires(!detail::is_table_instance_v<Tag>)
constexpr auto col(T Entity::*ptr) -> column_ref<Entity, T, Tag> {
    return column_ref<Entity, T, Tag>{ptr};
}

// ---------------------------------------------------------------------------
// Factory: col<table_instance<Entity, Tag>>()
// ---------------------------------------------------------------------------
// Usage:
//   using manager = table_instance<Employee, mgr>;
//   col<manager>(&Employee::id)  // -> column_ref<Employee, int, mgr>
template <typename Source, typename Entity, typename T>
    requires detail::is_table_instance_v<Source>
constexpr auto col(T Entity::*ptr) -> column_ref<Entity, T, detail::source_tag_t<Source>> {
    static_assert(std::is_same_v<detail::source_entity_t<Source>, Entity>,
        "col<table_instance<Entity, Tag>>() must receive a member pointer from Entity");
    return column_ref<Entity, T, detail::source_tag_t<Source>>{ptr};
}

// ---------------------------------------------------------------------------
// Factory: lit()
// ---------------------------------------------------------------------------

template <typename T>
constexpr auto lit(T &&v) -> literal<std::remove_cvref_t<T>> {
    /*
     * Wraps an lvalue or rvalue as a literal node, stripping cv/ref qualifiers
     * so the stored type is always a plain owning value type.
     *
     * This is the preferred semantic helper for SQL parameter nodes, even
     * though direct construction via CTAD is also supported.
     *
     * Key types involved:
     *   - literal<T>: the value-holding node that becomes "$N" at runtime.
     *   - std::remove_cvref_t<T>: ensures the stored type is unqualified.
     *
     * Preconditions:
     *   - T must be copy- or move-constructible.
     *
     * Postconditions:
     *   - Returned literal::value is a copy or move of v.
     *
     * Pitfalls:
     *   - Do not store references here; always normalise to an owning value.
     */
    return literal<std::remove_cvref_t<T>>{std::forward<T>(v)};
}

} // namespace atlas
