#include "atlas/pg/result.hpp"
#include "detail/result_handle_adopter.hpp"

#include <libpq-fe.h>

#include <charconv>
#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <utility>

namespace atlas::pg {

struct result::impl {
    impl(detail::result_handle result_handle, std::string connection_date_style) noexcept
        : handle(std::move(result_handle)), date_style(std::move(connection_date_style)) {
    }

    detail::result_handle handle{};
    std::string date_style{};
};

namespace {

[[nodiscard]] auto make_error(std::string message, errc code = errc::unknown) -> error {
    return error{std::move(message), code};
}

[[nodiscard]] auto make_empty_result_error() -> error {
    return make_error("result handle is empty", errc::invalid_state);
}

[[nodiscard]] auto make_out_of_range_error(std::string_view label, std::size_t index, std::size_t bound) -> error {
    return make_error(std::string(label) + " index " + std::to_string(index) + " is out of range for bound " +
                          std::to_string(bound),
                      errc::invalid_argument);
}

[[nodiscard]] auto make_too_large_error(std::string_view label, std::size_t index) -> error {
    return make_error(std::string(label) + " index " + std::to_string(index) + " exceeds libpq integer limits",
                      errc::invalid_argument);
}

[[nodiscard]] auto to_libpq_index(std::size_t index, std::string_view label) -> std::expected<int, error> {
    constexpr auto max_int = static_cast<std::size_t>(std::numeric_limits<int>::max());
    if (index > max_int) {
        return std::unexpected(make_too_large_error(label, index));
    }
    return static_cast<int>(index);
}

// The position of a cell that the result has.
struct cell_position {
    int row{};
    int column{};
};

[[nodiscard]] auto check_column(const PGresult *handle, std::size_t col) -> std::expected<int, error> {
    if (handle == nullptr) {
        return std::unexpected(make_empty_result_error());
    }
    const auto column = to_libpq_index(col, "column");
    if (!column) {
        return std::unexpected(column.error());
    }
    if (const int bound = PQnfields(handle); *column >= bound) {
        return std::unexpected(make_out_of_range_error("column", col, static_cast<std::size_t>(bound)));
    }
    return *column;
}

// When both indices are out of range, the error is about the column. A row index
// that does not fit in an int is reported first.
[[nodiscard]] auto check_cell(const PGresult *handle, std::size_t row, std::size_t col)
    -> std::expected<cell_position, error> {
    if (handle == nullptr) {
        return std::unexpected(make_empty_result_error());
    }
    const auto checked_row = to_libpq_index(row, "row");
    if (!checked_row) {
        return std::unexpected(checked_row.error());
    }
    const auto checked_column = check_column(handle, col);
    if (!checked_column) {
        return std::unexpected(checked_column.error());
    }
    if (const int bound = PQntuples(handle); *checked_row >= bound) {
        return std::unexpected(make_out_of_range_error("row", row, static_cast<std::size_t>(bound)));
    }
    return cell_position{*checked_row, *checked_column};
}

[[nodiscard]] auto map_result_status(ExecStatusType status) noexcept -> result_status {
    switch (status) {
    case PGRES_EMPTY_QUERY:
        return result_status::empty_query;
    case PGRES_COMMAND_OK:
        return result_status::command_ok;
    case PGRES_TUPLES_OK:
        return result_status::tuples_ok;
    case PGRES_COPY_OUT:
        return result_status::copy_out;
    case PGRES_COPY_IN:
        return result_status::copy_in;
    case PGRES_BAD_RESPONSE:
        return result_status::bad_response;
    case PGRES_NONFATAL_ERROR:
        return result_status::nonfatal_error;
    case PGRES_FATAL_ERROR:
        return result_status::fatal_error;
    case PGRES_COPY_BOTH:
        return result_status::copy_both;
    case PGRES_SINGLE_TUPLE:
        return result_status::single_tuple;
    // The build requires libpq >= 18, so the pipeline and chunk statuses are
    // always available.
    case PGRES_PIPELINE_SYNC:
        return result_status::pipeline_sync;
    case PGRES_PIPELINE_ABORTED:
        return result_status::pipeline_aborted;
    case PGRES_TUPLES_CHUNK:
        return result_status::tuples_chunk;
    default:
        return result_status::unknown;
    }
}

} // namespace

result::result() noexcept = default;
result::~result() = default;
result::result(result &&) noexcept = default;
auto result::operator=(result &&) noexcept -> result & = default;

result::result(std::unique_ptr<impl> state) noexcept : impl_(std::move(state)) {
}

auto result::empty() const noexcept -> bool {
    return rows() == 0U;
}

auto result::rows() const noexcept -> std::size_t {
    if (impl_ == nullptr || impl_->handle == nullptr) {
        return 0U;
    }
    return static_cast<std::size_t>(PQntuples(impl_->handle.get()));
}

auto result::columns() const noexcept -> std::size_t {
    if (impl_ == nullptr || impl_->handle == nullptr) {
        return 0U;
    }
    return static_cast<std::size_t>(PQnfields(impl_->handle.get()));
}

auto result::is_null(std::size_t row, std::size_t col) const -> std::expected<bool, error> {
    const auto cell = check_cell(impl_ ? impl_->handle.get() : nullptr, row, col);
    if (!cell) {
        return std::unexpected(cell.error());
    }
    return PQgetisnull(impl_->handle.get(), cell->row, cell->column) != 0;
}

auto result::field(std::size_t row, std::size_t col) const -> std::expected<std::optional<std::string_view>, error> {
    const auto cell = check_cell(impl_ ? impl_->handle.get() : nullptr, row, col);
    if (!cell) {
        return std::unexpected(cell.error());
    }
    if (PQgetisnull(impl_->handle.get(), cell->row, cell->column) != 0) {
        return std::optional<std::string_view>{};
    }

    const auto *value = PQgetvalue(impl_->handle.get(), cell->row, cell->column);
    const auto length = static_cast<std::size_t>(PQgetlength(impl_->handle.get(), cell->row, cell->column));
    return std::optional<std::string_view>{std::string_view{value, length}};
}

auto result::get(std::size_t row, std::size_t col) const -> std::expected<std::optional<std::string_view>, error> {
    return field(row, col);
}

auto result::status() const noexcept -> result_status {
    if (impl_ == nullptr || impl_->handle == nullptr) {
        return result_status::unknown;
    }
    return map_result_status(PQresultStatus(impl_->handle.get()));
}

auto result::error_message() const noexcept -> std::string_view {
    if (impl_ == nullptr || impl_->handle == nullptr) {
        return {};
    }

    const auto *message = PQresultErrorMessage(impl_->handle.get());
    if (message == nullptr) {
        return {};
    }

    return std::string_view{message};
}

auto result::command_tag() const noexcept -> std::string_view {
    if (impl_ == nullptr || impl_->handle == nullptr) {
        return {};
    }
    const char *tag = PQcmdStatus(impl_->handle.get());
    return tag == nullptr ? std::string_view{} : std::string_view{tag};
}

auto result::affected_rows() const noexcept -> std::uint64_t {
    if (impl_ == nullptr || impl_->handle == nullptr) {
        return 0U;
    }
    // Empty when the command reports no count, which leaves the zero in place.
    const std::string_view text{PQcmdTuples(impl_->handle.get())};
    std::uint64_t count = 0U;
    std::from_chars(text.data(), text.data() + text.size(), count);
    return count;
}

auto result::column_type(std::size_t col) const -> std::expected<oid, error> {
    const auto column = check_column(impl_ ? impl_->handle.get() : nullptr, col);
    if (!column) {
        return std::unexpected(column.error());
    }
    return PQftype(impl_->handle.get(), *column);
}

auto result::date_style() const noexcept -> std::string_view {
    return impl_ == nullptr ? std::string_view{} : std::string_view{impl_->date_style};
}

auto detail::result_handle_adopter::make(result_handle handle, std::string date_style) -> result {
    return result{std::make_unique<result::impl>(std::move(handle), std::move(date_style))};
}

} // namespace atlas::pg
