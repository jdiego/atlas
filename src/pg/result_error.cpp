#include "detail/result_error.hpp"

#include <string>
#include <utility>

namespace atlas::pg::detail {

namespace {

[[nodiscard]] auto diagnostic(const PGresult *handle, int field_code) -> std::string {
    const auto *field = PQresultErrorField(handle, field_code);
    return field != nullptr ? std::string{field} : std::string{};
}

} // namespace

auto make_result_error(const PGresult *handle) -> error {
    std::string message{handle != nullptr ? PQresultErrorMessage(handle) : ""};
    while (message.ends_with('\n') || message.ends_with('\r')) {
        message.pop_back();
    }
    if (message.empty()) {
        message = "libpq command failed";
    }
    if (handle == nullptr) {
        return error{std::move(message), errc::unknown};
    }

    auto sqlstate = diagnostic(handle, PG_DIAG_SQLSTATE);
    const auto code = sqlstate_to_errc(sqlstate);
    error result{std::move(message), std::move(sqlstate), code};
    // The non-localized severity stays comparable whatever lc_messages says.
    result.severity = diagnostic(handle, PG_DIAG_SEVERITY_NONLOCALIZED);
    result.detail = diagnostic(handle, PG_DIAG_MESSAGE_DETAIL);
    result.hint = diagnostic(handle, PG_DIAG_MESSAGE_HINT);
    result.schema_name = diagnostic(handle, PG_DIAG_SCHEMA_NAME);
    result.table_name = diagnostic(handle, PG_DIAG_TABLE_NAME);
    result.column_name = diagnostic(handle, PG_DIAG_COLUMN_NAME);
    result.constraint_name = diagnostic(handle, PG_DIAG_CONSTRAINT_NAME);
    return result;
}

} // namespace atlas::pg::detail
