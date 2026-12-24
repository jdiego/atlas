#pragma once

// Compile-time checks over a complete table descriptor. mapping_of() turns each
// one into a static_assert, so a mapping mistake is reported by name instead of
// surfacing as a PostgreSQL error at runtime.

#include "atlas/query/comparison.hpp"
#include "atlas/schema/column.hpp"
#include "atlas/schema/constraints.hpp"
#include "atlas/schema/table.hpp"
#include "atlas/schema/type_traits.hpp"

#include <cstddef>
#include <optional>
#include <tuple>
#include <type_traits>

namespace atlas::detail {

template <typename T>
struct remove_optional {
    using type = T;
};

template <typename T>
struct remove_optional<std::optional<T>> {
    using type = T;
};

// True when `matches(left, right)` holds for any two distinct columns.
template <typename Entity, typename... Columns, typename Matches>
[[nodiscard]] constexpr auto any_column_pair(const table_t<Entity, Columns...> &table, Matches matches) -> bool {
    bool found = false;
    std::size_t left_index = 0;
    table.for_each_column([&](const auto &left) {
        std::size_t right_index = 0;
        table.for_each_column([&](const auto &right) {
            found = found || (left_index < right_index && matches(left, right));
            ++right_index;
        });
        ++left_index;
    });
    return found;
}

template <typename Table>
[[nodiscard]] constexpr auto has_duplicate_column_name(const Table &table) -> bool {
    return any_column_pair(table, [](const auto &left, const auto &right) { return left.name == right.name; });
}

template <typename Table>
[[nodiscard]] constexpr auto has_duplicate_member(const Table &table) -> bool {
    return any_column_pair(table, [](const auto &left, const auto &right) {
        if constexpr (std::is_same_v<decltype(left.member_ptr), decltype(right.member_ptr)>) {
            return left.member_ptr == right.member_ptr;
        } else {
            return false;
        }
    });
}

template <typename Member, typename Constraint>
inline constexpr bool is_foreign_key_compatible = true;

// Nullability may differ: a nullable foreign key can reference a primary key.
template <typename Member, typename RefEntity, typename RefMemberPtr>
inline constexpr bool is_foreign_key_compatible<Member, references_t<RefEntity, RefMemberPtr>> =
    std::is_same_v<typename remove_optional<Member>::type,
                   typename remove_optional<typename member_ptr_traits<RefMemberPtr>::type>::type>;

template <typename Member, typename Constraint>
inline constexpr bool is_default_compatible = true;

template <typename Member, typename Value>
inline constexpr bool is_default_compatible<Member, default_value_t<Value>> = comparable_with<const Value &, Member>;

// Whether a column of type Member can hold the value of a compatible default.
template <typename Member, typename Constraint>
[[nodiscard]] constexpr auto holds_default(const Constraint &constraint) -> bool {
    if constexpr (is_default_value<Constraint>) {
        using value = decltype(constraint.value);
        using target = comparison_type_t<Member>;
        if constexpr (needs_range_check_v<value, target>) {
            return holds_value<target>(constraint.value);
        }
    }
    return true;
}

template <typename Table>
[[nodiscard]] constexpr auto has_out_of_range_default(const Table &table) -> bool {
    bool found = false;
    table.for_each_column([&](const auto &column) {
        using member = typename std::remove_cvref_t<decltype(column)>::member_type;
        std::apply([&](const auto &...constraint) { found = found || !(holds_default<member>(constraint) && ...); },
                   column.constraints);
    });
    return found;
}

template <typename Column>
struct column_checks;

template <typename Entity, typename MemberPtr, typename... Constraints>
struct column_checks<column_t<Entity, MemberPtr, Constraints...>> {
    using member_type = typename member_ptr_traits<MemberPtr>::type;

    static constexpr bool is_primary_key = (std::is_same_v<Constraints, primary_key_t> || ...);
    static constexpr bool is_optional_primary_key = is_primary_key && is_optional_v<member_type>;
    static constexpr bool has_compatible_foreign_keys = (is_foreign_key_compatible<member_type, Constraints> && ...);
    static constexpr std::size_t default_count = (std::size_t{0} + ... + (is_default_value<Constraints> ? 1U : 0U));
    static constexpr bool has_compatible_defaults = (is_default_compatible<member_type, Constraints> && ...);
};

template <typename Table>
struct table_checks;

template <typename Entity, typename... Columns>
struct table_checks<table_t<Entity, Columns...>> {
    static constexpr std::size_t primary_key_count =
        (std::size_t{0} + ... + (column_checks<Columns>::is_primary_key ? 1U : 0U));
    static constexpr bool has_optional_primary_key = (column_checks<Columns>::is_optional_primary_key || ...);
    static constexpr bool has_compatible_foreign_keys = (column_checks<Columns>::has_compatible_foreign_keys && ...);
    static constexpr bool has_single_defaults = ((column_checks<Columns>::default_count <= 1) && ...);
    static constexpr bool has_compatible_defaults = (column_checks<Columns>::has_compatible_defaults && ...);
};

} // namespace atlas::detail
