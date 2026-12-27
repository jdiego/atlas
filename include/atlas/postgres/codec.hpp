#pragma once

#include "atlas/pg/error.hpp"
#include "atlas/pg/types.hpp"
#include "atlas/schema/constraints.hpp"
#include "atlas/schema/table.hpp"
#include "atlas/schema/type_traits.hpp"

#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <concepts>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace atlas {

template<typename T>
struct postgres_codec;

namespace detail {

[[nodiscard]] inline auto decoding_error(std::string message) -> pg::error {
    return pg::error{std::move(message), pg::errc::decoding_failure};
}

[[nodiscard]] inline auto required_text(std::optional<std::string_view> input, std::string_view type_name)
    -> std::expected<std::string_view, pg::error> {
    if (!input) {
        return std::unexpected(decoding_error("SQL NULL cannot be decoded as " + std::string{type_name}));
    }
    return *input;
}

template<typename T>
[[nodiscard]] auto decode_integral(std::optional<std::string_view> input)
    -> std::expected<T, pg::error> {
    auto text = required_text(input, "integer");
    if (!text) {
        return std::unexpected(text.error());
    }

    T parsed{};
    const auto result = std::from_chars(text->data(), text->data() + text->size(), parsed);
    if (result.ec != std::errc{} || result.ptr != text->data() + text->size()) {
        return std::unexpected(decoding_error("invalid integer: " + std::string{*text}));
    }
    return parsed;
}

template<typename T>
[[nodiscard]] auto encode_number(T input) -> std::expected<std::optional<std::string>, pg::error> {
    std::array<char, 128> buffer{};
    const auto result = std::to_chars(buffer.data(), buffer.data() + buffer.size(), input);
    if (result.ec != std::errc{}) {
        return std::unexpected(
            pg::error{"value cannot be encoded as a PostgreSQL text parameter", pg::errc::invalid_argument});
    }
    return std::optional<std::string>{std::string{buffer.data(), result.ptr}};
}

// Parse a whole PostgreSQL float4 or float8 text value, independently of the
// process locale. Empty when the text is malformed or overflows the type.
[[nodiscard]] auto parse_float(std::string_view text) -> std::optional<float>;
[[nodiscard]] auto parse_double(std::string_view text) -> std::optional<double>;

// Reads exactly `count` digits. std::from_chars would also accept a minus sign.
[[nodiscard]] inline auto parse_digits(std::string_view text, std::size_t offset, std::size_t count)
    -> std::optional<int> {
    if (offset + count > text.size()) {
        return std::nullopt;
    }
    int parsed = 0;
    for (const char digit : text.substr(offset, count)) {
        if (digit < '0' || digit > '9') {
            return std::nullopt;
        }
        parsed = parsed * 10 + (digit - '0');
    }
    return parsed;
}

// Whether ISO text holds a year that is not from 1 to 9999: PostgreSQL writes
// more than four digits, or BC at the end.
[[nodiscard]] inline auto has_unsupported_year(std::string_view text) -> bool {
    const auto digits = text.find_first_not_of("0123456789");
    return digits != std::string_view::npos && digits >= 4 && text[digits] == '-' &&
           (digits > 4 || text.ends_with(" BC"));
}

[[nodiscard]] inline auto decode_timestamp(std::string_view text)
    -> std::expected<std::chrono::system_clock::time_point, pg::error> {
    if (text == "infinity" || text == "-infinity") {
        return std::unexpected(decoding_error("an infinite timestamp has no time_point: " + std::string{text}));
    }
    if (has_unsupported_year(text)) {
        return std::unexpected(decoding_error("timestamp outside the years 1 to 9999: " + std::string{text}));
    }
    if (text.size() < 19 || text[4] != '-' || text[7] != '-' ||
        (text[10] != 'T' && text[10] != ' ') || text[13] != ':' || text[16] != ':') {
        return std::unexpected(decoding_error("invalid PostgreSQL timestamp: " + std::string{text}));
    }

    const auto year_value = parse_digits(text, 0, 4);
    const auto month_value = parse_digits(text, 5, 2);
    const auto day_value = parse_digits(text, 8, 2);
    const auto hour_value = parse_digits(text, 11, 2);
    const auto minute_value = parse_digits(text, 14, 2);
    const auto second_value = parse_digits(text, 17, 2);
    if (!year_value || !month_value || !day_value || !hour_value || !minute_value || !second_value ||
        *hour_value > 23 || *minute_value > 59 || *second_value > 60) {
        return std::unexpected(decoding_error("invalid PostgreSQL timestamp: " + std::string{text}));
    }

    const std::chrono::year_month_day date{
        std::chrono::year{*year_value}, std::chrono::month{static_cast<unsigned>(*month_value)},
        std::chrono::day{static_cast<unsigned>(*day_value)}};
    if (!date.ok()) {
        return std::unexpected(decoding_error("invalid PostgreSQL timestamp date: " + std::string{text}));
    }

    std::size_t cursor = 19;
    std::int64_t fractional_microseconds = 0;
    if (cursor < text.size() && text[cursor] == '.') {
        ++cursor;
        if (!parse_digits(text, cursor, 1)) {
            return std::unexpected(decoding_error("invalid PostgreSQL timestamp: " + std::string{text}));
        }
        std::size_t digits = 0;
        while (cursor < text.size() && text[cursor] >= '0' && text[cursor] <= '9') {
            if (digits < 6) {
                fractional_microseconds = fractional_microseconds * 10 + (text[cursor] - '0');
                ++digits;
            }
            ++cursor;
        }
        while (digits < 6) {
            fractional_microseconds *= 10;
            ++digits;
        }
    }

    std::chrono::seconds zone_offset{0};
    if (cursor < text.size() && text[cursor] != 'Z' && text[cursor] != 'z') {
        const char sign = text[cursor];
        if (sign != '+' && sign != '-') {
            return std::unexpected(decoding_error("invalid PostgreSQL timestamp zone: " + std::string{text}));
        }
        ++cursor;
        const auto zone_hour = parse_digits(text, cursor, 2);
        if (!zone_hour || *zone_hour > 23) {
            return std::unexpected(decoding_error("invalid PostgreSQL timestamp zone: " + std::string{text}));
        }
        cursor += 2;
        zone_offset = std::chrono::hours{*zone_hour};
        // Minutes, then seconds: dates from before standard time have both, as in -03:06:28.
        for (const std::chrono::seconds unit : {std::chrono::seconds{60}, std::chrono::seconds{1}}) {
            if (cursor == text.size() || text[cursor] != ':') {
                break;
            }
            const auto part = parse_digits(text, cursor + 1, 2);
            if (!part || *part > 59) {
                return std::unexpected(decoding_error("invalid PostgreSQL timestamp zone: " + std::string{text}));
            }
            cursor += 3;
            zone_offset += *part * unit;
        }
        if (sign == '-') {
            zone_offset = -zone_offset;
        }
    } else if (cursor < text.size()) {
        ++cursor;
    }

    if (cursor != text.size()) {
        return std::unexpected(decoding_error("invalid trailing timestamp data: " + std::string{text}));
    }

    using namespace std::chrono;
    const auto local = sys_days{date} + hours{*hour_value} + minutes{*minute_value} +
                       seconds{*second_value} + microseconds{fractional_microseconds};
    const auto utc = local - zone_offset;

    // Microseconds hold every four-digit year, but system_clock may count
    // nanoseconds, which only reach 2262.
    if (utc < ceil<microseconds>(system_clock::time_point::min()) ||
        utc > floor<microseconds>(system_clock::time_point::max())) {
        return std::unexpected(decoding_error("timestamp out of range for system_clock: " + std::string{text}));
    }
    return system_clock::time_point{duration_cast<system_clock::duration>(utc.time_since_epoch())};
}

template<typename Result>
[[nodiscard]] auto result_cell(const Result &result, std::size_t row, std::size_t column)
    -> std::expected<std::optional<std::string_view>, pg::error> {
    auto cell = result.get(row, column);
    if constexpr (requires { cell.error(); }) {
        if (!cell) {
            return std::unexpected(cell.error());
        }
        return *cell;
    } else {
        return cell;
    }
}

} // namespace detail

template<std::integral T>
    requires(!std::same_as<T, bool>)
struct postgres_codec<T> {
    [[nodiscard]] static auto encode(T input) -> std::expected<std::optional<std::string>, pg::error> {
        return detail::encode_number(input);
    }

    [[nodiscard]] static auto decode(std::optional<std::string_view> input) -> std::expected<T, pg::error> {
        return detail::decode_integral<T>(input);
    }
};

template<std::floating_point T>
    requires(std::same_as<T, float> || std::same_as<T, double>)
struct postgres_codec<T> {
    [[nodiscard]] static auto encode(T input) -> std::expected<std::optional<std::string>, pg::error> {
        if (!std::isfinite(input)) {
            return std::optional<std::string>{std::isnan(input) ? "NaN" : (input < 0 ? "-Infinity" : "Infinity")};
        }
        return detail::encode_number(input);
    }

    [[nodiscard]] static auto decode(std::optional<std::string_view> input) -> std::expected<T, pg::error> {
        auto text = detail::required_text(input, "floating-point value");
        if (!text) {
            return std::unexpected(text.error());
        }
        const auto parsed = [&] {
            if constexpr (std::same_as<T, float>) {
                return detail::parse_float(*text);
            } else {
                return detail::parse_double(*text);
            }
        }();
        if (!parsed) {
            return std::unexpected(detail::decoding_error("invalid floating-point value: " + std::string{*text}));
        }
        return *parsed;
    }
};

template<>
struct postgres_codec<bool> {
    [[nodiscard]] static auto encode(bool input) -> std::expected<std::optional<std::string>, pg::error> {
        return std::optional<std::string>{input ? "t" : "f"};
    }

    [[nodiscard]] static auto decode(std::optional<std::string_view> input) -> std::expected<bool, pg::error> {
        auto text = detail::required_text(input, "boolean");
        if (!text) {
            return std::unexpected(text.error());
        }
        if (*text == "t" || *text == "true" || *text == "1") {
            return true;
        }
        if (*text == "f" || *text == "false" || *text == "0") {
            return false;
        }
        return std::unexpected(detail::decoding_error("invalid boolean: " + std::string{*text}));
    }
};

template<>
struct postgres_codec<std::string> {
    [[nodiscard]] static auto encode(const std::string &input)
        -> std::expected<std::optional<std::string>, pg::error> {
        if (input.find('\0') != std::string::npos) {
            return std::unexpected(
                pg::error{"text parameter contains an embedded NUL byte", pg::errc::invalid_argument});
        }
        return std::optional<std::string>{input};
    }

    [[nodiscard]] static auto decode(std::optional<std::string_view> input)
        -> std::expected<std::string, pg::error> {
        auto text = detail::required_text(input, "string");
        if (!text) {
            return std::unexpected(text.error());
        }
        return std::string{*text};
    }
};

template<>
struct postgres_codec<std::string_view> {
    [[nodiscard]] static auto encode(std::string_view input)
        -> std::expected<std::optional<std::string>, pg::error> {
        if (input.find('\0') != std::string_view::npos) {
            return std::unexpected(
                pg::error{"text parameter contains an embedded NUL byte", pg::errc::invalid_argument});
        }
        return std::optional<std::string>{std::string{input}};
    }
};

template<typename T>
struct postgres_codec<std::optional<T>> {
    [[nodiscard]] static auto encode(const std::optional<T> &input)
        -> std::expected<std::optional<std::string>, pg::error> {
        if (!input) {
            return std::optional<std::string>{};
        }
        return postgres_codec<T>::encode(*input);
    }

    [[nodiscard]] static auto decode(std::optional<std::string_view> input)
        -> std::expected<std::optional<T>, pg::error> {
        if (!input) {
            return std::optional<T>{};
        }
        auto decoded = postgres_codec<T>::decode(input);
        if (!decoded) {
            return std::unexpected(decoded.error());
        }
        return std::optional<T>{std::move(*decoded)};
    }
};

template<>
struct postgres_codec<pg_uuid> {
    [[nodiscard]] static auto encode(const pg_uuid &input)
        -> std::expected<std::optional<std::string>, pg::error> {
        const auto &b = input.bytes;
        return std::optional<std::string>{std::format(
            "{:02x}{:02x}{:02x}{:02x}-{:02x}{:02x}-{:02x}{:02x}-{:02x}{:02x}-{:02x}{:02x}{:02x}{:02x}{:02x}{:02x}",
            b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], b[8], b[9], b[10], b[11], b[12], b[13],
            b[14], b[15])};
    }

    [[nodiscard]] static auto decode(std::optional<std::string_view> input) -> std::expected<pg_uuid, pg::error> {
        auto text = detail::required_text(input, "UUID");
        if (!text) {
            return std::unexpected(text.error());
        }
        if (text->size() != 36 || (*text)[8] != '-' || (*text)[13] != '-' || (*text)[18] != '-' ||
            (*text)[23] != '-') {
            return std::unexpected(detail::decoding_error("invalid UUID: " + std::string{*text}));
        }

        pg_uuid output{};
        std::size_t byte = 0;
        for (std::size_t cursor = 0; cursor < text->size();) {
            if ((*text)[cursor] == '-') {
                ++cursor;
                continue;
            }
            unsigned value{};
            const auto result = std::from_chars(text->data() + cursor, text->data() + cursor + 2, value, 16);
            if (result.ec != std::errc{} || result.ptr != text->data() + cursor + 2 || byte >= output.bytes.size()) {
                return std::unexpected(detail::decoding_error("invalid UUID: " + std::string{*text}));
            }
            output.bytes[byte++] = static_cast<std::uint8_t>(value);
            cursor += 2;
        }
        if (byte != output.bytes.size()) {
            return std::unexpected(detail::decoding_error("invalid UUID: " + std::string{*text}));
        }
        return output;
    }
};

template<>
struct postgres_codec<std::vector<std::uint8_t>> {
    [[nodiscard]] static auto encode(const std::vector<std::uint8_t> &input)
        -> std::expected<std::optional<std::string>, pg::error> {
        std::string output{"\\x"};
        output.reserve(2 + input.size() * 2);
        for (const auto byte : input) {
            output += std::format("{:02x}", byte);
        }
        return std::optional<std::string>{std::move(output)};
    }

    [[nodiscard]] static auto decode(std::optional<std::string_view> input)
        -> std::expected<std::vector<std::uint8_t>, pg::error> {
        auto text = detail::required_text(input, "bytea");
        if (!text) {
            return std::unexpected(text.error());
        }
        if (text->starts_with("\\x")) {
            text->remove_prefix(2);
        }
        if (text->size() % 2 != 0) {
            return std::unexpected(detail::decoding_error("invalid hex bytea"));
        }
        std::vector<std::uint8_t> output;
        output.reserve(text->size() / 2);
        for (std::size_t cursor = 0; cursor < text->size(); cursor += 2) {
            unsigned value{};
            const auto result = std::from_chars(text->data() + cursor, text->data() + cursor + 2, value, 16);
            if (result.ec != std::errc{} || result.ptr != text->data() + cursor + 2) {
                return std::unexpected(detail::decoding_error("invalid hex bytea"));
            }
            output.push_back(static_cast<std::uint8_t>(value));
        }
        return output;
    }
};

template<>
struct postgres_codec<std::chrono::system_clock::time_point> {
    [[nodiscard]] static auto encode(const std::chrono::system_clock::time_point &input)
        -> std::expected<std::optional<std::string>, pg::error> {
        using namespace std::chrono;
        // PostgreSQL timestamps store microseconds; anything coarser loses data.
        const auto microseconds_value = floor<microseconds>(input);
        // decode_timestamp reads four-digit years only. Compare the time itself:
        // year holds 16 bits, so a distant date would wrap into the valid range.
        constexpr sys_days first_day{year{1} / January / day{1}};
        constexpr sys_days end_day{year{10000} / January / day{1}};
        if (microseconds_value < first_day || microseconds_value >= end_day) {
            return std::unexpected(
                pg::error{"a timestamp must be within the years 1 to 9999", pg::errc::invalid_argument});
        }
        const auto day_point = floor<days>(microseconds_value);
        const year_month_day date{day_point};
        const hh_mm_ss time{microseconds_value - day_point};
        return std::optional<std::string>{std::format(
            "{:04}-{:02}-{:02}T{:02}:{:02}:{:02}.{:06}Z", static_cast<int>(date.year()),
            static_cast<unsigned>(date.month()), static_cast<unsigned>(date.day()), time.hours().count(),
            time.minutes().count(), time.seconds().count(), time.subseconds().count())};
    }

    [[nodiscard]] static auto decode(std::optional<std::string_view> input)
        -> std::expected<std::chrono::system_clock::time_point, pg::error> {
        auto text = detail::required_text(input, "timestamp");
        if (!text) {
            return std::unexpected(text.error());
        }
        return detail::decode_timestamp(*text);
    }
};

namespace detail {

// Whether the declaration of an enum gives its underlying type, as in
// `enum class status` or `enum status : int`. Only such an enum can be
// initialized from an integer in braces.
template <typename Enum>
concept has_fixed_underlying_type = requires { Enum{std::underlying_type_t<Enum>{}}; };

} // namespace detail

// Without a fixed underlying type, the compiler chooses the integer, and reading
// a value that no enumerator needs is undefined behaviour. The check is here, and
// not in a constraint, so that every use of such an enum gives this message.
template<typename T>
    requires std::is_enum_v<T>
struct postgres_codec<T> {
    static_assert(detail::has_fixed_underlying_type<T>,
                  "declare the underlying type of the enum, as in `enum status : int`, or specialize postgres_codec "
                  "for it");

    using underlying_type = std::underlying_type_t<T>;

    [[nodiscard]] static auto encode(T input) -> std::expected<std::optional<std::string>, pg::error> {
        return postgres_codec<underlying_type>::encode(static_cast<underlying_type>(input));
    }

    [[nodiscard]] static auto decode(std::optional<std::string_view> input) -> std::expected<T, pg::error> {
        auto value = postgres_codec<underlying_type>::decode(input);
        if (!value) {
            return std::unexpected(value.error());
        }
        return static_cast<T>(*value);
    }
};

template<typename T>
concept postgres_parameter = requires(const std::remove_cvref_t<T> &input) {
    { postgres_codec<std::remove_cvref_t<T>>::encode(input) }
        -> std::same_as<std::expected<std::optional<std::string>, pg::error>>;
};

template<typename T>
concept postgres_result = requires(std::optional<std::string_view> input) {
    { postgres_codec<std::remove_cvref_t<T>>::decode(input) }
        -> std::same_as<std::expected<std::remove_cvref_t<T>, pg::error>>;
};

template<postgres_parameter T>
[[nodiscard]] auto encode_parameter(const T &input)
    -> std::expected<std::optional<std::string>, pg::error> {
    return postgres_codec<std::remove_cvref_t<T>>::encode(input);
}

template<postgres_result T>
[[nodiscard]] auto decode_value(std::optional<std::string_view> input)
    -> std::expected<std::remove_cvref_t<T>, pg::error> {
    return postgres_codec<std::remove_cvref_t<T>>::decode(input);
}

namespace detail {

inline constexpr pg::oid timestamp_oid = 1114;
inline constexpr pg::oid timestamptz_oid = 1184;

// Decodes one cell of a result. When a timestamp cannot be read and the
// connection does not use the ISO DateStyle, the error names the one in use.
template <postgres_result T, typename Result>
[[nodiscard]] auto decode_result_cell(const Result &result, std::size_t row, std::size_t column)
    -> std::expected<std::remove_cvref_t<T>, pg::error> {
    auto cell = result_cell(result, row, column);
    if (!cell) {
        return std::unexpected(std::move(cell.error()));
    }
    auto decoded = decode_value<T>(*cell);
    if constexpr (requires { result.date_style(); result.column_type(column); }) {
        const std::string_view style = result.date_style();
        if (!decoded && !style.empty() && !pg::detail::is_iso_date_style(style)) {
            const auto type = result.column_type(column);
            if (type && (*type == timestamp_oid || *type == timestamptz_oid)) {
                decoded.error().message +=
                    " (atlas needs the ISO DateStyle, but the connection has \"" + std::string{style} + "\")";
            }
        }
    }
    return decoded;
}

// Calls visit(column) for each column of a table, in declaration order, and stops
// at the first error, which it returns.
template <typename Entity, typename... Columns, typename Visit>
[[nodiscard]] auto try_for_each_column(const table_t<Entity, Columns...> &table, Visit visit)
    -> std::expected<void, pg::error> {
    std::expected<void, pg::error> visited{};
    std::apply([&](const auto &...columns) { (void)((visited = visit(columns)).has_value() && ...); }, table.columns);
    return visited;
}

} // namespace detail

// Decodes an entity from consecutive cells, in the order its table declares the
// columns. first_column is where they start in the row.
template <typename Entity, typename Result, typename... Columns>
[[nodiscard]] auto decode_row(const Result &result, std::size_t row, const table_t<Entity, Columns...> &table,
                              std::size_t first_column = 0) -> std::expected<Entity, pg::error> {
    Entity entity{};
    std::size_t next_index = first_column;

    const auto decoded_all =
        detail::try_for_each_column(table, [&](const auto &column) -> std::expected<void, pg::error> {
            using member_type = typename std::remove_cvref_t<decltype(column)>::member_type;
            static_assert(postgres_result<member_type>, "mapped member type has no PostgreSQL result codec");

            auto decoded = detail::decode_result_cell<member_type>(result, row, next_index++);
            if (!decoded) {
                return std::unexpected(decoded.error());
            }
            column.set(entity, std::move(*decoded));
            return {};
        });
    if (!decoded_all) {
        return std::unexpected(decoded_all.error());
    }
    return entity;
}

// As decode_row, for an entity whose row may be missing, as after a LEFT JOIN. It
// is missing when its primary key is NULL or, without one, when every column is.
template <typename Entity, typename Result, typename... Columns>
[[nodiscard]] auto decode_optional_row(const Result &result, std::size_t row, const table_t<Entity, Columns...> &table,
                                       std::size_t first_column = 0)
    -> std::expected<std::optional<Entity>, pg::error> {
    constexpr bool has_primary_key = (Columns::template has_constraint<primary_key_t>() || ...);
    bool missing = true;
    std::size_t next_index = first_column;

    const auto read_all = detail::try_for_each_column(table, [&](const auto &column) -> std::expected<void, pg::error> {
        const auto current_index = next_index++;
        using column_type = std::remove_cvref_t<decltype(column)>;
        if constexpr (!has_primary_key || column_type::template has_constraint<primary_key_t>()) {
            const auto cell = detail::result_cell(result, row, current_index);
            if (!cell) {
                return std::unexpected(cell.error());
            }
            missing = missing && !cell->has_value();
        }
        return {};
    });
    if (!read_all) {
        return std::unexpected(read_all.error());
    }
    if (missing) {
        return std::optional<Entity>{};
    }
    return decode_row(result, row, table, first_column).transform([](Entity &&entity) {
        return std::optional<Entity>{std::move(entity)};
    });
}

} // namespace atlas
