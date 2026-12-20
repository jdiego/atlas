#pragma once

#include "atlas/detail/baseline.hpp"

#include <concepts>
#include <tuple>

namespace atlas::detail {

// Appends a single type to a std::tuple type.
template <typename Tuple, typename Elem>
struct tuple_append;

template <typename... Ts, typename Elem>
struct tuple_append<std::tuple<Ts...>, Elem> {
    using type = std::tuple<Ts..., Elem>;
};

template <typename Tuple, typename Elem>
using tuple_append_t = typename tuple_append<Tuple, Elem>::type;

// The integer types std::in_range accepts: no bool and no character types.
template<typename T>
concept range_checkable_integer =
    std::integral<T> && !std::same_as<T, bool> && !std::same_as<T, char> && !std::same_as<T, wchar_t> &&
    !std::same_as<T, char8_t> && !std::same_as<T, char16_t> && !std::same_as<T, char32_t>;

} // namespace atlas::detail
