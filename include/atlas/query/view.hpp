#pragma once
//
// Views: plain structs that a session fills with the columns and aggregates of a
// query. The binding is declared once, next to the struct:
//
//   constexpr auto atlas_view(PostLine *) {
//       return atlas::make_view<PostLine>(atlas::field(&PostLine::title, &Post::title),
//                                         atlas::field(&PostLine::author, &User::name));
//   }
//
// A view names no table: the query supplies FROM and the joins.

#include "atlas/query/aggregate.hpp"
#include "atlas/query/expr.hpp"
#include "atlas/query/projection.hpp"
#include "atlas/query/select.hpp"
#include "atlas/schema/mapping.hpp"

#include <concepts>
#include <cstddef>
#include <tuple>
#include <type_traits>
#include <utility>

namespace atlas {

// ---------------------------------------------------------------------------
// field, make_view
// ---------------------------------------------------------------------------

// A member of a view and the expression that fills it.
template <typename Owner, typename Member, typename Expression>
struct view_field {
    using owner_type = Owner;
    using member_type = Member;
    using expression_type = Expression;

    Member Owner::*member;
    Expression expression;
};

// Binds a member of a view to a column or an aggregate. The member's type must be
// the type the expression has in the query that fills the view.
template <typename Owner, typename Member, typename Expression>
    requires std::is_object_v<Member>
[[nodiscard]] constexpr auto field(Member Owner::*member, Expression expression)
    -> view_field<Owner, Member, select_expr_t<Expression>> {
    static_assert(is_column_ref<select_expr_t<Expression>> || is_aggregate<select_expr_t<Expression>>,
                  "field() takes a column or an aggregate, not all<Entity>()");
    return {member, detail::normalize_select_col(std::move(expression))};
}

namespace detail {

template <typename T>
inline constexpr bool is_view_field_v = false;

template <typename Owner, typename Member, typename Expression>
inline constexpr bool is_view_field_v<view_field<Owner, Member, Expression>> = true;

} // namespace detail

// The binding of a view: one field per member.
template <typename View, typename... Fields>
struct view_t {
    using view_type = View;

    std::tuple<Fields...> fields;
};

// Creates the binding that atlas_view(View *) returns.
template <typename View, typename... Fields>
[[nodiscard]] constexpr auto make_view(Fields... fields) -> view_t<View, Fields...> {
    static_assert(sizeof...(Fields) > 0 && (detail::is_view_field_v<Fields> && ...),
                  "make_view() takes one field(member, expression) for each member of the view");
    static_assert((std::is_base_of_v<typename Fields::owner_type, View> && ...),
                  "make_view<View>() takes fields that bind members of View");
    return {std::tuple<Fields...>{fields...}};
}

// ---------------------------------------------------------------------------
// mapped_view, view_of
// ---------------------------------------------------------------------------

namespace detail {

// As for atlas_mapping: only an overload in the view's namespace is viable.
void atlas_view() = delete;

template <typename View>
constexpr auto adl_view(View *view) -> decltype(atlas_view(view)) {
    return atlas_view(view);
}

template <typename View>
using view_binding_t = decltype(adl_view(static_cast<std::remove_cvref_t<View> *>(nullptr)));

template <typename Binding, typename View>
inline constexpr bool is_binding_of = false;

template <typename View, typename... Fields>
inline constexpr bool is_binding_of<view_t<View, Fields...>, View> = true;

// True when the type specializes std::tuple_size, which replaces its members in a
// structured binding.
template <typename View>
concept has_custom_decomposition = requires { sizeof(std::tuple_size<View>); };

// Only its return type is used: the number of members a view decomposes into.
template <typename View>
[[nodiscard]] auto decompose(View &view) {
    [[maybe_unused]] auto &[... members] = view;
    return std::integral_constant<std::size_t, sizeof...(members)>{};
}

template <typename View>
inline constexpr std::size_t member_count = decltype(decompose(std::declval<View &>()))::value;

template <typename View, typename... Fields>
[[nodiscard]] constexpr auto binds_a_member_twice(const view_t<View, Fields...> &binding) -> bool {
    const auto is_repeated = [&binding](const auto &field) {
        const auto same_member = [&field](const auto &other) {
            if constexpr (std::same_as<decltype(field.member), decltype(other.member)>) {
                return field.member == other.member;
            } else {
                return false;
            }
        };
        // Every field matches itself.
        return std::apply(
            [&](const auto &...others) { return (std::size_t{0} + ... + (same_member(others) ? 1U : 0U)) > 1; },
            binding.fields);
    };
    return std::apply([&](const auto &...fields) { return (is_repeated(fields) || ...); }, binding.fields);
}

} // namespace detail

// A struct with a binding declared by atlas_view.
template <typename View>
concept mapped_view = requires {
    typename detail::view_binding_t<View>;
    requires detail::is_binding_of<detail::view_binding_t<View>, std::remove_cvref_t<View>>;
};

// The binding of a view, checked: a mistake in it does not compile.
template <mapped_view View>
[[nodiscard]] consteval auto view_of() {
    using view_type = std::remove_cvref_t<View>;
    constexpr auto binding = detail::adl_view(static_cast<view_type *>(nullptr));
    constexpr bool binds_twice = detail::binds_a_member_twice(binding);
    constexpr bool is_decomposable = !detail::has_custom_decomposition<view_type>;

    static_assert(!mapped_entity<view_type>, "invalid atlas_view: a type cannot be both a mapped entity and a view");
    static_assert(std::default_initializable<view_type>, "invalid atlas_view: a view must be default-constructible");
    static_assert(!binds_twice, "invalid atlas_view: a member is bound more than once");
    static_assert(is_decomposable, "invalid atlas_view: a view cannot specialize std::tuple_size");
    if constexpr (is_decomposable && !binds_twice) {
        static_assert(detail::member_count<view_type> == std::tuple_size_v<decltype(binding.fields)>,
                      "invalid atlas_view: a member of the view is not bound");
    }
    return binding;
}

namespace detail {

// The query that selects the expressions of a view, in the order of its fields.
template <typename View>
[[nodiscard]] consteval auto select_view() {
    return std::apply([](const auto &...fields) { return atlas::select(fields.expression...); },
                      view_of<View>().fields);
}

// ---------------------------------------------------------------------------
// check_field_types
// ---------------------------------------------------------------------------

template <typename Field, typename LeftJoined>
consteval void check_field_type() {
    using expression_type = typename Field::expression_type;
    using member_type = typename Field::member_type;
    constexpr bool matches = std::same_as<member_type, selected_type_t<expression_type, LeftJoined>>;
    constexpr bool lacks_optional =
        may_be_missing<expression_type, LeftJoined> && std::same_as<member_type, expression_result_t<expression_type>>;

    static_assert(matches || !lacks_optional,
                  "a view field bound to a column that left_join() brings in must be std::optional");
    static_assert(matches || lacks_optional, "a view field must have the type of the expression it is bound to");
}

// Rejects a view with a field whose type is not the one its expression has in a
// query whose sources in LeftJoined come from a left join.
template <typename View, typename LeftJoined>
consteval void check_field_types() {
    []<typename Bound, typename... Fields>(std::type_identity<view_t<Bound, Fields...>>) {
        (check_field_type<Fields, LeftJoined>(), ...);
    }(std::type_identity<view_binding_t<View>>{});
}

} // namespace detail

} // namespace atlas
