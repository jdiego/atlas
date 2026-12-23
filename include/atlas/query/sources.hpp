#pragma once
//
// The sources of a query: its FROM entity and the entities it joins.
//
// A query may only name its sources, which is checked at compile time, and each
// of them has its own alias, which is chosen when the query is rendered.

#include "atlas/query/join.hpp"
#include "atlas/query/source.hpp"
#include "atlas/query/sql_serialize.hpp"
#include "atlas/schema/storage.hpp"

#include <algorithm>
#include <concepts>
#include <cstddef>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace atlas::detail {

// ---------------------------------------------------------------------------
// query_sources_t, left_joined_sources_t
// ---------------------------------------------------------------------------
// A std::tuple is only a list of types here: a source is an entity or a
// table_instance, and none is ever constructed.

template <typename From, typename Joins>
struct query_sources;

template <typename From, typename... Joins>
struct query_sources<From, std::tuple<Joins...>> {
    using type = std::tuple<From, typename Joins::source_type...>;
};

// The FROM source, then every joined source in the order of the joins.
template <typename From, typename Joins>
using query_sources_t = typename query_sources<From, Joins>::type;

template <typename Found, typename... Joins>
struct left_joined_sources {
    using type = Found;
};

template <typename... Found, typename Join, typename... Rest>
struct left_joined_sources<std::tuple<Found...>, Join, Rest...>
    : left_joined_sources<std::conditional_t<Join::kind == join_kind::left,
                                             std::tuple<Found..., typename Join::source_type>, std::tuple<Found...>>,
                          Rest...> {};

template <typename Joins>
struct left_joined_sources_of;

template <typename... Joins>
struct left_joined_sources_of<std::tuple<Joins...>> : left_joined_sources<std::tuple<>, Joins...> {};

// The sources whose row may be missing.
template <typename Joins>
using left_joined_sources_t = typename left_joined_sources_of<Joins>::type;

template <typename Source, typename Sources>
inline constexpr bool is_source_in = false;

template <typename Source, typename... Sources>
inline constexpr bool is_source_in<Source, std::tuple<Sources...>> = (std::same_as<Source, Sources> || ...);

// ---------------------------------------------------------------------------
// names_only
// ---------------------------------------------------------------------------

// Whether an expression, predicate or order clause names no source but Sources.
template <typename Node, typename Sources>
[[nodiscard]] consteval auto names_only() -> bool {
    if constexpr (requires { typename Node::source_type; }) {
        return is_source_in<typename Node::source_type, Sources>;
    } else if constexpr (requires { &Node::lhs, &Node::rhs; }) {
        return names_only<decltype(Node::lhs), Sources>() && names_only<decltype(Node::rhs), Sources>();
    } else if constexpr (requires { &Node::inner; }) {
        return names_only<decltype(Node::inner), Sources>();
    } else if constexpr (requires { &Node::col; }) {
        return names_only<decltype(Node::col), Sources>();
    } else if constexpr (requires { &Node::aggregate; }) {
        return names_only<decltype(Node::aggregate), Sources>();
    } else {
        // A literal, COUNT(*), or no predicate at all.
        return true;
    }
}

template <typename Nodes, typename Sources>
inline constexpr bool all_name_only = false;

template <typename... Nodes, typename Sources>
inline constexpr bool all_name_only<std::tuple<Nodes...>, Sources> = (names_only<Nodes, Sources>() && ...);

// Whether each ON predicate names only Known, the sources joined before it and
// its own. PostgreSQL does not look ahead to later joins.
template <typename Known, typename... Joins>
inline constexpr bool joins_look_back = true;

template <typename... Known, typename Join, typename... Rest>
inline constexpr bool joins_look_back<std::tuple<Known...>, Join, Rest...> =
    names_only<decltype(Join::on), std::tuple<Known..., typename Join::source_type>>() &&
    joins_look_back<std::tuple<Known..., typename Join::source_type>, Rest...>;

template <typename From, typename Joins>
inline constexpr bool joins_are_in_order = false;

template <typename From, typename... Joins>
inline constexpr bool joins_are_in_order<From, std::tuple<Joins...>> = joins_look_back<std::tuple<From>, Joins...>;

// ---------------------------------------------------------------------------
// Aliases
// ---------------------------------------------------------------------------

// Aliases are written without quotes, so PostgreSQL ignores their case.
[[nodiscard]] constexpr auto same_alias(std::string_view left, std::string_view right) -> bool {
    const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; };
    return std::ranges::equal(left, right, {}, lower, lower);
}

// A tag whose alias can be read at compile time.
template <typename Tag>
concept has_constant_alias =
    has_alias<Tag> && requires { typename std::integral_constant<std::size_t, std::string_view{Tag::alias}.size()>; };

template <typename Source>
[[nodiscard]] consteval auto constant_alias() -> std::string_view {
    if constexpr (has_constant_alias<source_tag_t<Source>>) {
        return std::string_view{source_tag_t<Source>::alias};
    } else {
        return {};
    }
}

template <typename Sources>
inline constexpr bool has_repeated_source = false;

template <typename First, typename... Rest>
inline constexpr bool has_repeated_source<std::tuple<First, Rest...>> =
    (std::same_as<First, Rest> || ...) || has_repeated_source<std::tuple<Rest...>>;

template <typename Sources>
inline constexpr bool has_repeated_tag_alias = false;

template <typename First, typename... Rest>
inline constexpr bool has_repeated_tag_alias<std::tuple<First, Rest...>> =
    (!constant_alias<First>().empty() && (same_alias(constant_alias<First>(), constant_alias<Rest>()) || ...)) ||
    has_repeated_tag_alias<std::tuple<Rest...>>;

// Gives every source its own alias. Tag::alias is kept as it is. The others get
// the first letter of their table, followed by a number when it is taken.
template <typename... Sources, typename... Tables>
[[nodiscard]] auto assign_aliases(std::type_identity<std::tuple<Sources...>>, const storage_t<Tables...> &db)
    -> std::vector<source_alias> {
    std::vector<source_alias> assigned;
    assigned.reserve(sizeof...(Sources));

    const auto keep_tag_alias = [&]<typename Source>(std::type_identity<Source>) {
        if constexpr (has_alias<source_tag_t<Source>>) {
            assigned.push_back({&source_key<Source>, table_alias<source_tag_t<Source>>({})});
        }
    };
    (keep_tag_alias(std::type_identity<Sources>{}), ...);

    const auto choose_alias = [&]<typename Source>(std::type_identity<Source>) {
        if constexpr (!has_alias<source_tag_t<Source>>) {
            const auto initial = table_alias<void>(db.template get_table<source_entity_t<Source>>().name);
            auto alias = initial;
            const auto taken = [&](const source_alias &other) { return same_alias(other.alias, alias); };
            for (std::size_t number = 2; std::ranges::any_of(assigned, taken); ++number) {
                alias = initial + std::to_string(number);
            }
            assigned.push_back({&source_key<Source>, std::move(alias)});
        }
    };
    (choose_alias(std::type_identity<Sources>{}), ...);

    return assigned;
}

} // namespace atlas::detail
