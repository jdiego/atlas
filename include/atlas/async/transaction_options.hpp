#pragma once

#include "atlas/pg/error.hpp"

#include <expected>
#include <optional>
#include <string>

namespace atlas {

// PostgreSQL also accepts READ UNCOMMITTED but runs it as READ COMMITTED, so it
// has no enumerator here. Both enums are int-sized, so that an out-of-range
// integer cast to one is refused rather than wrapped to a valid value.
enum class isolation_level { read_committed, repeatable_read, serializable };

enum class access_mode { read_write, read_only };

// Settings for one transaction. An option left unset keeps the server's default.
struct transaction_options {
    std::optional<isolation_level> isolation{};
    std::optional<access_mode> access{};
};

namespace detail {

// The BEGIN that applies `options`, or invalid_argument when one of them is not
// a named enumerator: dropping it would start a weaker transaction than asked.
[[nodiscard]] auto begin_statement(const transaction_options &options) -> std::expected<std::string, pg::error>;

} // namespace detail

} // namespace atlas
