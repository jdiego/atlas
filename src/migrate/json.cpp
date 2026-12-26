#include "json.hpp"

#include "text.hpp"

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace atlas::migrate::detail::json {

namespace {

// A snapshot has 6. The limit keeps a hostile file from using up the stack.
constexpr std::size_t max_depth = 32;

[[nodiscard]] auto is_digit(char character) -> bool {
    return character >= '0' && character <= '9';
}

// The length of the number at the start of text, or 0 if there is none.
[[nodiscard]] auto number_length(std::string_view text) -> std::size_t {
    std::size_t at = 0;
    const auto take = [&](std::string_view accepted) {
        const bool found = at < text.size() && accepted.contains(text[at]);
        at += found ? 1 : 0;
        return found;
    };
    const auto take_digits = [&] {
        const auto start = at;
        while (at < text.size() && is_digit(text[at])) {
            ++at;
        }
        return at > start;
    };

    take("-");
    if (!take("0") && !take_digits()) {
        return 0;
    }
    if (take(".") && !take_digits()) {
        return 0;
    }
    if (take("eE")) {
        take("+-");
        if (!take_digits()) {
            return 0;
        }
    }
    return at;
}

void append_utf8(std::string &text, std::uint32_t code_point) {
    const auto continuation = [&](unsigned shift) {
        text.push_back(static_cast<char>(0x80U | ((code_point >> shift) & 0x3FU)));
    };
    if (code_point < 0x80) {
        text.push_back(static_cast<char>(code_point));
    } else if (code_point < 0x800) {
        text.push_back(static_cast<char>(0xC0U | (code_point >> 6U)));
        continuation(0);
    } else if (code_point < 0x10000) {
        text.push_back(static_cast<char>(0xE0U | (code_point >> 12U)));
        continuation(6);
        continuation(0);
    } else {
        text.push_back(static_cast<char>(0xF0U | (code_point >> 18U)));
        continuation(12);
        continuation(6);
        continuation(0);
    }
}

class parser {
public:
    explicit parser(std::string_view text) : rest_{text} {
    }

    [[nodiscard]] auto parse_file() -> std::expected<value, error> {
        auto result = parse_value(0);
        if (!result) {
            return result;
        }
        skip_spaces();
        if (!rest_.empty()) {
            return fail("expected the end of the file");
        }
        return result;
    }

private:
    [[nodiscard]] auto fail(std::string message) const -> std::unexpected<error> {
        return std::unexpected(error{.line = line_, .message = std::move(message)});
    }

    void skip_spaces() {
        while (!rest_.empty() && std::string_view{" \t\r\n"}.contains(rest_.front())) {
            line_ += rest_.front() == '\n' ? 1U : 0U;
            rest_.remove_prefix(1);
        }
    }

    // Removes the token if the text starts with it.
    [[nodiscard]] auto take(std::string_view token) -> bool {
        const bool found = rest_.starts_with(token);
        rest_.remove_prefix(found ? token.size() : 0);
        return found;
    }

    [[nodiscard]] auto parse_value(std::size_t depth) -> std::expected<value, error> {
        skip_spaces();
        value result{.line = line_};
        if (rest_.starts_with('{') || rest_.starts_with('[')) {
            if (depth == max_depth) {
                return fail("too many levels of nesting");
            }
            result.type = rest_.starts_with('{') ? kind::object : kind::list;
            rest_.remove_prefix(1);
            return parse_items(std::move(result), depth + 1);
        }
        if (take("\"")) {
            auto text = parse_string();
            if (!text) {
                return std::unexpected(std::move(text.error()));
            }
            result.type = kind::string;
            result.text = *std::move(text);
            return result;
        }
        for (const std::string_view word : {"null", "true", "false"}) {
            if (rest_.starts_with(word)) {
                result.type = word == "null" ? kind::null : kind::boolean;
                return take_literal(std::move(result), word.size());
            }
        }
        if (const auto length = number_length(rest_); length > 0) {
            result.type = kind::number;
            return take_literal(std::move(result), length);
        }
        return fail("expected a value");
    }

    // A word or a number ends where no letter, digit or other part of one follows,
    // so `truely` is not `true`.
    [[nodiscard]] auto take_literal(value result, std::size_t length) -> std::expected<value, error> {
        const auto after = rest_.substr(length);
        const bool ends = after.empty() || std::string_view{" \t\r\n,:]}[{\""}.contains(after.front());
        if (!ends) {
            return fail("expected a value");
        }
        result.text = rest_.substr(0, length);
        rest_ = after;
        return result;
    }

    // The items of a list or an object, after its opening bracket.
    [[nodiscard]] auto parse_items(value result, std::size_t depth) -> std::expected<value, error> {
        const std::string_view close = result.type == kind::object ? "}" : "]";
        skip_spaces();
        if (take(close)) {
            return result;
        }
        while (true) {
            auto item = result.type == kind::object ? parse_field(result, depth) : parse_value(depth);
            if (!item) {
                return item;
            }
            result.items.push_back(*std::move(item));
            skip_spaces();
            if (take(close)) {
                return result;
            }
            if (!take(",")) {
                return fail(std::format("expected ',' or '{}'", close));
            }
        }
    }

    [[nodiscard]] auto parse_field(const value &object, std::size_t depth) -> std::expected<value, error> {
        skip_spaces();
        if (!take("\"")) {
            return fail("expected a field name");
        }
        auto name = parse_string();
        if (!name) {
            return std::unexpected(std::move(name.error()));
        }
        if (object.find(*name) != nullptr) {
            return fail(std::format("field {} appears twice", printable(*name)));
        }
        skip_spaces();
        if (!take(":")) {
            return fail("expected ':'");
        }
        auto field = parse_value(depth);
        if (field) {
            field->name = *std::move(name);
        }
        return field;
    }

    // The text of a string, after its opening quote.
    [[nodiscard]] auto parse_string() -> std::expected<std::string, error> {
        std::string text;
        while (!rest_.empty()) {
            const char character = rest_.front();
            if (static_cast<std::uint8_t>(character) < 0x20) {
                return fail("a control character in a string is not escaped");
            }
            rest_.remove_prefix(1);
            if (character == '"') {
                if (!is_utf8(text)) {
                    return fail("a string is not valid UTF-8");
                }
                return text;
            }
            if (character != '\\') {
                text.push_back(character);
            } else if (auto escape = parse_escape(text); !escape) {
                return std::unexpected(std::move(escape.error()));
            }
        }
        return fail("a string has no closing quote");
    }

    // Adds the character of an escape to text, after its backslash.
    [[nodiscard]] auto parse_escape(std::string &text) -> std::expected<void, error> {
        constexpr std::string_view escapes = "\"\\/bfnrt";
        constexpr std::string_view characters = "\"\\/\b\f\n\r\t";
        if (rest_.empty()) {
            return fail("a string has no closing quote");
        }
        if (take("u")) {
            return parse_unicode_escape(text);
        }
        const auto index = escapes.find(rest_.front());
        if (index == std::string_view::npos) {
            return fail(std::format("unknown escape {}", "\"\\" + printable(rest_.substr(0, 1)).substr(1)));
        }
        text.push_back(characters[index]);
        rest_.remove_prefix(1);
        return {};
    }

    // Characters above U+FFFF take two escapes, a high and a low surrogate.
    [[nodiscard]] auto parse_unicode_escape(std::string &text) -> std::expected<void, error> {
        const auto first = parse_code_unit();
        if (!first) {
            return std::unexpected(first.error());
        }
        if (*first < 0xD800 || *first > 0xDFFF) {
            append_utf8(text, *first);
            return {};
        }
        constexpr std::string_view half = "a string has half of a surrogate pair";
        if (*first > 0xDBFF || !take("\\u")) {
            return fail(std::string{half});
        }
        const auto second = parse_code_unit();
        if (!second) {
            return std::unexpected(second.error());
        }
        if (*second < 0xDC00 || *second > 0xDFFF) {
            return fail(std::string{half});
        }
        append_utf8(text, 0x10000 + ((*first - 0xD800) << 10U) + (*second - 0xDC00));
        return {};
    }

    [[nodiscard]] auto parse_code_unit() -> std::expected<std::uint32_t, error> {
        const auto digits = rest_.substr(0, 4);
        std::uint32_t unit = 0;
        const auto [end, code] = std::from_chars(digits.data(), digits.data() + digits.size(), unit, 16);
        if (code != std::errc{} || end != digits.data() + 4) {
            return fail("expected four hexadecimal digits after \\u");
        }
        rest_.remove_prefix(4);
        return unit;
    }

    std::string_view rest_;
    std::size_t line_{1};
};

} // namespace

auto value::find(std::string_view field) const -> const value * {
    if (type != kind::object) {
        return nullptr;
    }
    const auto found = std::ranges::find(items, field, &value::name);
    return found == items.end() ? nullptr : &*found;
}

auto parse(std::string_view text) -> std::expected<value, error> {
    return parser{text}.parse_file();
}

} // namespace atlas::migrate::detail::json
