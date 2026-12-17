#include "atlas/async/transaction_options.hpp"

#include <string_view>

namespace atlas::detail {

namespace {

// Both return an empty view for a value that is not a named enumerator.
[[nodiscard]] constexpr auto isolation_clause(isolation_level level) noexcept -> std::string_view {
    switch (level) {
    case isolation_level::read_committed:
        return "ISOLATION LEVEL READ COMMITTED";
    case isolation_level::repeatable_read:
        return "ISOLATION LEVEL REPEATABLE READ";
    case isolation_level::serializable:
        return "ISOLATION LEVEL SERIALIZABLE";
    }
    return {};
}

[[nodiscard]] constexpr auto access_clause(access_mode mode) noexcept -> std::string_view {
    switch (mode) {
    case access_mode::read_write:
        return "READ WRITE";
    case access_mode::read_only:
        return "READ ONLY";
    }
    return {};
}

} // namespace

auto begin_statement(const transaction_options &options) -> std::expected<std::string, pg::error> {
    std::string sql{"BEGIN"};
    if (options.isolation) {
        const auto clause = isolation_clause(*options.isolation);
        if (clause.empty()) {
            return std::unexpected(pg::error{"unknown isolation level", pg::errc::invalid_argument});
        }
        sql.append(" ").append(clause);
    }
    if (options.access) {
        const auto clause = access_clause(*options.access);
        if (clause.empty()) {
            return std::unexpected(pg::error{"unknown access mode", pg::errc::invalid_argument});
        }
        sql.append(options.isolation ? ", " : " ").append(clause);
    }
    return sql;
}

} // namespace atlas::detail
