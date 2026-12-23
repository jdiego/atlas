#pragma once

#include "atlas/detail/baseline.hpp"

#include <string>
#include <string_view>
#include <utility>
namespace atlas::pg {

enum class errc {
    unknown,
    invalid_argument,
    invalid_state,
    connection_failure,
    unique_violation,
    foreign_key_violation,
    not_null_violation,
    check_violation,
    exclusion_violation,
    serialization_failure,
    deadlock_detected,
    query_canceled,
    undefined_table,
    syntax_error,
    transaction_aborted,
    decoding_failure,
    mapping_failure,
    not_found,
    multiple_rows,
    read_only_transaction,
    grouping_error,
};

[[nodiscard]] inline auto sqlstate_to_errc(std::string_view sqlstate) noexcept -> errc {
    if (sqlstate == "23505") {
        return errc::unique_violation;
    }
    if (sqlstate == "23503") {
        return errc::foreign_key_violation;
    }
    if (sqlstate == "23502") {
        return errc::not_null_violation;
    }
    if (sqlstate == "23514") {
        return errc::check_violation;
    }
    if (sqlstate == "23P01") {
        return errc::exclusion_violation;
    }
    if (sqlstate == "40001") {
        return errc::serialization_failure;
    }
    if (sqlstate == "40P01") {
        return errc::deadlock_detected;
    }
    if (sqlstate == "57014") {
        return errc::query_canceled;
    }
    if (sqlstate == "57P01") {
        return errc::connection_failure;
    }
    if (sqlstate == "42P01") {
        return errc::undefined_table;
    }
    if (sqlstate == "42601") {
        return errc::syntax_error;
    }
    if (sqlstate == "42803") {
        return errc::grouping_error;
    }
    if (sqlstate == "25006") {
        return errc::read_only_transaction;
    }
    if (sqlstate == "25P02") {
        return errc::transaction_aborted;
    }
    return errc::unknown;
}

struct error {
    std::string message{};
    std::string sqlstate{};
    errc code{errc::unknown};

    // Diagnostics reported by the server. Each is empty when PostgreSQL did not
    // send it, and all are empty for errors raised on the client side.
    std::string severity{};
    std::string detail{};
    std::string hint{};
    std::string schema_name{};
    std::string table_name{};
    std::string column_name{};
    std::string constraint_name{};

    error() = default;

    error(std::string msg, errc erro_code) : message(std::move(msg)), code(erro_code) {
    }

    error(std::string msg, std::string state, errc erro_code)
        : message(std::move(msg)), sqlstate(std::move(state)), code(erro_code) {
    }

    [[nodiscard]] auto is_retryable() const noexcept -> bool {
        return code == errc::connection_failure || code == errc::serialization_failure ||
               code == errc::deadlock_detected;
    }
};

} // namespace atlas::pg
