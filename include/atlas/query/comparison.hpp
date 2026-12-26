#pragma once
//
// Which values a column can be compared with, and how a query stores them.
//
// Everything that pairs a column with a value goes through make_operand(): the
// named predicates, the operators and the set() of an insert or an update. A
// value is compared as the column's type, ignoring std::optional:
//
//   - an integer fits any integer column, if its value does. The value is only
//     known when the query runs, so it keeps its own type here and
//     serialize_context::bind_as reports one that is out of range;
//   - an integer or a floating-point value fits a floating-point column;
//   - a floating-point value does not fit an integer column;
//   - bool only goes with bool, and a character with no numeric column;
//   - NULL is not a value to compare with: use is_null() or is_not_null();
//   - another column must have the same type;
//   - anything else must convert implicitly to the column's type.
//
// The same rules decide which default_value() a column accepts, in
// schema/validation.hpp.

#include "atlas/detail/type_utils.hpp"
#include "atlas/query/expr.hpp"
#include "atlas/schema/type_traits.hpp"

#include <concepts>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace atlas::detail {

template <typename T>
struct comparison_type {
    using type = T;
};

template <typename T>
struct comparison_type<std::optional<T>> {
    using type = T;
};

// The type a column's values are compared as.
template <typename Column>
using comparison_type_t = typename comparison_type<std::remove_cvref_t<Column>>::type;

template <typename V>
inline constexpr bool is_null_value_v = is_optional_v<V> || std::same_as<std::remove_cvref_t<V>, std::nullopt_t>;

template <typename V>
inline constexpr bool is_bool_v = std::same_as<std::remove_cvref_t<V>, bool>;

template <typename V>
inline constexpr bool is_character_v =
    std::integral<std::remove_cvref_t<V>> && !is_bool_v<V> && !range_checkable_integer<std::remove_cvref_t<V>>;

template <typename V, typename Column>
[[nodiscard]] consteval auto is_comparable_value() -> bool {
    using target = comparison_type_t<Column>;
    using value = std::remove_cvref_t<V>;

    if constexpr (is_null_value_v<V> || is_bool_v<V> != is_bool_v<target>) {
        return false;
    } else if constexpr (range_checkable_integer<value> && range_checkable_integer<target>) {
        return true;
    } else if constexpr (std::floating_point<target> &&
                         (std::floating_point<value> || range_checkable_integer<value>)) {
        return true;
    } else if constexpr (std::is_arithmetic_v<target> && is_character_v<V>) {
        // '7' would be compared as 55.
        return std::same_as<value, target>;
    } else if constexpr (std::is_arithmetic_v<target>) {
        // Braces reject a conversion that could change the value, such as one
        // from a class that converts to double.
        return std::is_convertible_v<V, target> && requires { target{std::declval<V>()}; };
    } else if constexpr (std::same_as<target, std::string>) {
        // std::string_view only converts explicitly, but loses nothing.
        return std::is_convertible_v<V, target> || std::is_convertible_v<V, std::string_view>;
    } else {
        return std::is_convertible_v<V, target>;
    }
}

template <typename V, typename Column>
concept comparable_with = is_comparable_value<V, Column>();

// True when converting Value to Target must wait until the value is known.
template <typename Value, typename Target>
inline constexpr bool needs_range_check_v =
    !std::same_as<Value, Target> && ((range_checkable_integer<Value> && range_checkable_integer<Target>) ||
                                     (std::floating_point<Value> && std::floating_point<Target>));

// Whether Target can hold value, up to the rounding of a floating-point type.
template <typename Target, typename T>
[[nodiscard]] constexpr auto holds_value(T value) -> bool {
    if constexpr (std::integral<T>) {
        return std::in_range<Target>(value);
    } else if constexpr (sizeof(T) > sizeof(Target)) {
        constexpr T infinity = std::numeric_limits<T>::infinity();
        constexpr T max = std::numeric_limits<Target>::max();
        const bool is_finite = value > -infinity && value < infinity;
        return !is_finite || (value >= -max && value <= max);
    } else {
        return true;
    }
}

// The value a query keeps. It owns its data, so a stored query does not refer to
// the caller's.
template <typename Column, typename V>
    requires comparable_with<V, Column>
[[nodiscard]] constexpr auto store_value(V &&value) {
    using target = comparison_type_t<Column>;
    using source = std::remove_cvref_t<V>;

    if constexpr (needs_range_check_v<source, target>) {
        return source{value};
    } else if constexpr (std::floating_point<target> && std::integral<source>) {
        return static_cast<target>(value);
    } else if constexpr (std::same_as<target, std::string> && !std::is_convertible_v<V, target>) {
        return std::string{static_cast<std::string_view>(std::forward<V>(value))};
    } else {
        target stored = std::forward<V>(value);
        return stored;
    }
}

template <typename Column, typename V>
using stored_value_t = decltype(store_value<Column>(std::declval<V>()));

// Explains why a value was refused. Split from is_comparable_value so that each
// rule has its own message.
template <typename V, typename Column>
consteval void explain_value() {
    using target = comparison_type_t<Column>;
    using value = std::remove_cvref_t<V>;

    if constexpr (is_null_value_v<V>) {
        static_assert(always_false<V>, "a column cannot be compared with NULL or an optional value: "
                                       "use is_null() or is_not_null(), or compare with the contained value");
    } else if constexpr (is_bool_v<V> != is_bool_v<target>) {
        static_assert(always_false<V>, "bool can only be used with bool");
    } else if constexpr (std::floating_point<value> && std::integral<target>) {
        static_assert(always_false<V>, "an integer column does not accept a floating-point value");
    } else if constexpr (is_character_v<V> && std::is_arithmetic_v<target> && !std::same_as<value, target>) {
        static_assert(always_false<V>, "a numeric column does not accept a character");
    } else {
        static_assert(comparable_with<V, Column>, "the value does not convert to the column's type");
    }
}

// The right-hand side of a comparison with a column of type Column: another
// column, or a literal that becomes a parameter.
template <typename Column, typename V>
[[nodiscard]] constexpr auto make_operand(V &&value) {
    using source = std::remove_cvref_t<V>;

    if constexpr (std::is_member_object_pointer_v<source>) {
        return make_operand<Column>(atlas::col(value));
    } else if constexpr (is_column_ref<source>) {
        static_assert(std::same_as<comparison_type_t<Column>, comparison_type_t<typename source::value_type>>,
                      "columns of different types cannot be compared or assigned");
        return source{value.ptr};
    } else {
        explain_value<V, Column>();
        if constexpr (comparable_with<V, Column>) {
            return literal<stored_value_t<Column, V>>{store_value<Column>(std::forward<V>(value))};
        }
    }
}

// The value that the set() of an insert or an update gives a column of type
// Column. The comparison rules apply, except that a nullable column also takes
// NULL: as std::nullopt or as an optional holding a value the rules accept.
template <typename Column, typename V>
[[nodiscard]] constexpr auto make_assignment(V &&value) {
    using source = std::remove_cvref_t<V>;

    if constexpr (!is_null_value_v<V>) {
        return make_operand<Column>(std::forward<V>(value));
    } else if constexpr (!is_optional_v<Column>) {
        static_assert(always_false<V>, "set() cannot assign NULL or an optional value: the column is not nullable");
    } else if constexpr (std::same_as<source, std::nullopt_t>) {
        return literal<std::remove_cv_t<Column>>{std::nullopt};
    } else {
        using contained = typename source::value_type;
        explain_value<contained, Column>();
        if constexpr (comparable_with<contained, Column>) {
            using stored = std::optional<stored_value_t<Column, contained>>;
            return literal<stored>{value ? stored{store_value<Column>(static_cast<contained>(*std::forward<V>(value)))}
                                         : stored{}};
        }
    }
}

// PostgreSQL's built-in text types: text, character and character varying.
template <typename Column>
[[nodiscard]] consteval auto is_text_column() -> bool {
    using target = comparison_type_t<Column>;
    if constexpr (std::same_as<target, std::string>) {
        return true;
    } else if constexpr (pg_mappable<target>) {
        constexpr pg_oid oid = pg_type<target>::oid;
        return oid == 25 || oid == 1042 || oid == 1043;
    } else {
        return false;
    }
}

} // namespace atlas::detail
