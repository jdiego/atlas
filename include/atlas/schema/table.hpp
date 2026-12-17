#pragma once

//
// Aggregates columns into a named table descriptor.
//
// entity_type is exposed as a public alias so that storage_t can map an
// Entity type to the right table at compile time using if constexpr.
//
// for_each_column drives both DDL generation (ddl.hpp) and row decoding
// (postgres/codec.hpp): it visits every column_t in declaration order, which
// guarantees that SQL column order and parameter array order are identical.
//
// find_column is used by references_t resolution in DDL: given a member
// pointer to the referenced column, it locates the column_t that holds its
// name and type information. Also exposed as a free function for ergonomics.

#include <cstddef>
#include <optional>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>

#include "atlas/schema/column.hpp"

namespace atlas {

namespace detail {
// A column found by member pointer. Not named column_ref, which would hide the
// query builder's atlas::column_ref from the rest of atlas::detail.
template<typename... Columns>
struct table_column {
    using tuple_type = std::tuple<Columns...>;

    constexpr table_column(
        std::string_view name,
        const tuple_type& columns,
        std::size_t index) noexcept
        : name(name), columns(&columns), index(index) {}

    template<typename Constraint>
    [[nodiscard]] constexpr auto has_constraint() const noexcept -> bool {
        bool result = false;

        [&]<std::size_t... Indices>(std::index_sequence<Indices...>) {
            (void)(((index == Indices)
                ? (result = std::get<Indices>(*columns).template has_constraint<Constraint>(), true)
                : false) || ...);
        }(std::index_sequence_for<Columns...>{});

        return result;
    }

    std::string_view name;

private:
    const tuple_type* columns = nullptr;
    std::size_t index = 0;
};

} // namespace detail

// ---------------------------------------------------------------------------
// table_t
// ---------------------------------------------------------------------------

template<typename Entity, typename... Columns>
struct table_t {
    using entity_type = Entity;

    std::string_view       name;
    std::tuple<Columns...> columns;

    static constexpr std::size_t column_count = sizeof...(Columns);

    // Invoke fn(conlumn) for each column in declaration order.
    template<typename F>
    constexpr void for_each_column(F&& fn) const {
        std::apply([&](const auto&... col) {
            (fn(col), ...);
        }, columns);
    }

    // Return a typed proxy to the column whose member_ptr == ptr, or nullopt
    // when the member is not mapped.
    template<typename MemberPtr>
    [[nodiscard]] constexpr auto try_find_column(MemberPtr ptr) const -> std::optional<detail::table_column<Columns...>> {
        std::optional<detail::table_column<Columns...>> found;

        [&]<std::size_t... Indices>(std::index_sequence<Indices...>) {
            ([&] {
                const auto& col = std::get<Indices>(columns);
                if constexpr (std::is_same_v<decltype(col.member_ptr), MemberPtr>) {
                    if (!found && col.member_ptr == ptr) {
                        found.emplace(col.name, columns, Indices);
                    }
                }
            }(), ...);
        }(std::index_sequence_for<Columns...>{});

        return found;
    }

    // As try_find_column, for callers that require the column to be mapped.
    // Runtime code should use try_find_column, which does not throw.
    template<typename MemberPtr>
    [[nodiscard]] constexpr auto find_column(MemberPtr ptr) const {
        const auto found = try_find_column(ptr);
        if (!found) {
            throw "find_column: member pointer not found in this table";
        }

        return *found;
    }
};

// ---------------------------------------------------------------------------
// Free function overload — delegates to member for ergonomics.
// ---------------------------------------------------------------------------
 
template<typename Entity, typename... Columns, typename MemberPtr>
[[nodiscard]] constexpr auto find_column(const table_t<Entity, Columns...>& tbl, MemberPtr ptr)
{
    return tbl.find_column(ptr);
}

// ---------------------------------------------------------------------------
// Factory
// ---------------------------------------------------------------------------

template<typename Entity, typename... Columns>
constexpr auto make_table(std::string_view name, Columns&&... cols) -> table_t<Entity, std::remove_cvref_t<Columns>...>
{
    static_assert((is_column<Columns> && ...), "all arguments after name must satisfy is_column");
    static_assert((std::is_same_v<typename std::remove_cvref_t<Columns>::entity_type, Entity> && ...),
                  "all mapped columns must belong to the table entity");
    return { name, std::tuple<std::remove_cvref_t<Columns>...>(std::forward<Columns>(cols)...)};
}

// ---------------------------------------------------------------------------
// Concept
// ---------------------------------------------------------------------------

namespace detail {

template<typename T>
struct is_table_impl : std::false_type {};

template<typename Entity, typename... Columns>
struct is_table_impl<table_t<Entity, Columns...>> : std::true_type {};

} // namespace detail

template<typename T>
concept is_table = detail::is_table_impl<std::remove_cvref_t<T>>::value;

} // namespace atlas
