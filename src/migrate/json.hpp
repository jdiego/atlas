#pragma once

// Reads JSON (RFC 8259) into values that remember their line, so that an error
// can point at it. It is strict: a field that appears twice is an error, and so is
// text that is not UTF-8. Numbers keep the text that the file has.

#include <cstddef>
#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <vector>

namespace atlas::migrate::detail::json {

enum class kind : std::uint8_t { null, boolean, number, string, list, object };

struct value {
    kind type{};
    std::size_t line{};         // where it starts, counted from 1
    std::string name{};         // of the field, for a value in an object
    std::string text{};         // of a string without its escapes, or of a null, boolean or number as written
    std::vector<value> items{}; // of a list or an object

    // The field with this name, or nullptr.
    [[nodiscard]] auto find(std::string_view field) const -> const value *;
};

struct error {
    std::size_t line{};
    std::string message{};
};

[[nodiscard]] auto parse(std::string_view text) -> std::expected<value, error>;

} // namespace atlas::migrate::detail::json
