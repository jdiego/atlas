#pragma once

#include <string>
#include <string_view>

namespace atlas::migrate::detail {

// The SHA-256 of text, in lower-case hexadecimal.
[[nodiscard]] auto sha256_hex(std::string_view text) -> std::string;

} // namespace atlas::migrate::detail
