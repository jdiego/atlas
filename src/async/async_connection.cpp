#include "atlas/async/async_connection.hpp"
#include "async/detail/connect_poll_state.hpp"
#include "async/detail/descriptor_observer.hpp"
#include "async/detail/result_status.hpp"
#include "async/detail/statement_cache.hpp"
#include "atlas/pg/error.hpp"
#include "atlas/pg/result.hpp"
#include "pg/detail/result_error.hpp"
#include "pg/detail/result_handle_adopter.hpp"
#include <boost/asio/as_tuple.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <libpq-fe.h>

#include <memory>
#include <string>
#include <utility>

namespace atlas {

namespace {

struct cancel_connection_deleter {
    void operator()(PGcancelConn *cancel) const noexcept {
        if (cancel != nullptr) {
            PQcancelFinish(cancel);
        }
    }
};

using cancel_connection_handle = std::unique_ptr<PGcancelConn, cancel_connection_deleter>;

// Drives the PQconnectPoll handshake to completion, keeping `fd` in sync with
// PQsocket(): libpq can swap the socket underneath us during SSL/GSS
// negotiation, including replacing it with a new socket using the same number.
[[nodiscard]] pg_awaitable<void> poll_until_connected(PGconn *conn, detail::descriptor_observer &fd) {
    using descriptor = asio::posix::stream_descriptor;

    auto status = detail::initial_connect_poll_status;
    for (;;) {
        const auto action = detail::connect_poll_action_for(status);

        if (action == detail::connect_poll_action::connected) {
            co_return pg_expected<void>{};
        }
        if (action == detail::connect_poll_action::failed) {
            co_return std::unexpected(pg::error{PQerrorMessage(conn), pg::errc::connection_failure});
        }
        if (action != detail::connect_poll_action::poll_again) {
            const int current_fd = PQsocket(conn);
            if (current_fd < 0) {
                co_return std::unexpected(
                    pg::error{"connection socket closed during handshake", pg::errc::connection_failure});
            }
            if (auto assign_error = fd.mirror(current_fd); assign_error) {
                co_return std::unexpected(pg::error{assign_error.message(), pg::errc::connection_failure});
            }

            const auto wait_type =
                (action == detail::connect_poll_action::wait_read) ? descriptor::wait_read : descriptor::wait_write;

            auto ec = co_await fd.wait(wait_type);
            if (ec) {
                co_return std::unexpected(pg::error{ec.message(), pg::errc::connection_failure});
            }
        }

        status = PQconnectPoll(conn);
    }
}

// The DateStyle that the server last reported, or empty when it reported none.
// libpq keeps it up to date after a SET, without a query.
[[nodiscard]] auto current_date_style(const PGconn *conn) -> std::string {
    const char *style = PQparameterStatus(conn, "DateStyle");
    return style != nullptr ? std::string{style} : std::string{};
}

// Atlas reads timestamps as ISO text only. A server that does not report its
// DateStyle is accepted: decoding still rejects what it cannot read.
[[nodiscard]] auto check_date_style(const PGconn *conn) -> pg_expected<void> {
    const auto style = current_date_style(conn);
    if (style.empty() || pg::detail::is_iso_date_style(style)) {
        return {};
    }
    return std::unexpected(pg::error{"atlas needs the ISO DateStyle, but this connection has \"" + style +
                                         "\"; add options=-cDateStyle=ISO to the connection string, or change the "
                                         "setting of the role, the database or the server",
                                     pg::errc::invalid_state});
}

// Whether a cached statement no longer fits the server's state: its result would
// have other column types (0A000), the server does not know it (26000), or it
// does not pass analysis (class 42), as when a parameter keeps the type that its
// column had before a schema change.
[[nodiscard]] auto is_outdated_statement(const pg::error &error) noexcept -> bool {
    return error.sqlstate == "0A000" || error.sqlstate == "26000" || error.sqlstate.starts_with("42");
}

// Whether the failure may come from such a parameter, and as well from the value
// sent: a data exception (class 22), or a type that no longer exists (XX000).
[[nodiscard]] auto may_be_outdated_statement(const pg::error &error) noexcept -> bool {
    return error.sqlstate.starts_with("22") || error.sqlstate == "XX000";
}

} // namespace

// ── Private constructor ────────────────────────────────────────────────────

async_connection::async_connection(PGconn *raw, executor_type ex, std::chrono::milliseconds cleanup_budget,
                                   std::size_t statement_cache_size)
    : pg_conn_{raw}, conn_fd_{ex, PQsocket(raw)}, executor_{std::move(ex)}, cleanup_budget_{cleanup_budget},
      statements_{std::make_unique<detail::statement_cache>(statement_cache_size, PQbackendPID(raw))} {
}

// ── Move operations ────────────────────────────────────────────────────────

async_connection::async_connection(async_connection &&other) noexcept
    : pg_conn_{std::exchange(other.pg_conn_, nullptr)}, conn_fd_{std::move(other.conn_fd_)},
      executor_{std::move(other.executor_)}, cleanup_budget_{other.cleanup_budget_},
      query_in_progress_{std::exchange(other.query_in_progress_, false)},
      transport_failed_{std::exchange(other.transport_failed_, false)}, statements_{std::move(other.statements_)} {
}

async_connection &async_connection::operator=(async_connection &&other) noexcept {
    /*
     * Move-assigns another async_connection, cleaning up the current one first.
     *
     * Key types involved:
     *   - asio::posix::stream_descriptor: move-only; owns the fd unless released
     *
     * Preconditions:
     *   - No coroutine is suspended on conn_fd_ (caller must cancel first).
     *
     * Postconditions:
     *   - this->pg_conn_ == former other.pg_conn_; other.pg_conn_ == nullptr.
     *   - Old pg_conn_ (if any) is PQfinish'd after conn_fd_.release().
     *
     * Pitfalls:
     *   - Must call conn_fd_.release() BEFORE PQfinish. PQfinish closes the socket fd
     *     that conn_fd_ still holds. Closing while conn_fd_ owns it causes double-close (UB).
     *
     */
    if (this == &other)
        return *this;
    this->cleanup();
    this->pg_conn_ = std::exchange(other.pg_conn_, nullptr);
    this->conn_fd_ = std::move(other.conn_fd_);
    this->executor_ = std::move(other.executor_);
    this->cleanup_budget_ = other.cleanup_budget_;
    this->query_in_progress_ = std::exchange(other.query_in_progress_, false);
    this->transport_failed_ = std::exchange(other.transport_failed_, false);
    this->statements_ = std::move(other.statements_);
    return *this;
}

// ── Destructor ─────────────────────────────────────────────────────────────

async_connection::~async_connection() {
    /*
     * Cleanly destroys the connection by releasing the Asio fd handle
     * before letting libpq close the socket.
     *
     * Preconditions:
     *   - No coroutine is currently suspended waiting on conn_fd_.
     *
     * Postconditions:
     *   - pg_conn_ resources are freed; socket fd is closed exactly once (by PQfinish).
     *
     * Pitfalls:
     *   - Skipping conn_fd_.release() before PQfinish causes double-close: Asio's
     *     stream_descriptor destructor calls close(fd) after PQfinish already did.
     *
     */
    this->cleanup();
}

void async_connection::cleanup() noexcept {
    if (this->pg_conn_ != nullptr) {
        // Detach before PQfinish: both close the same fd, and letting the
        // descriptor close it after libpq did would hit an unrelated fd.
        detail::detach_descriptor(this->conn_fd_);
        PQfinish(this->pg_conn_);
        this->pg_conn_ = nullptr;
    }
    this->query_in_progress_ = false;
    this->transport_failed_ = false;
    this->statements_.reset();
}

// ── Static factory ─────────────────────────────────────────────────────────
// Not a coroutine: it copies `connstr` before it returns, because a coroutine
// would read it only once it is awaited.
pg_awaitable<async_connection> async_connection::connect(executor_type ex, std::string_view connstr,
                                                         std::chrono::milliseconds cleanup_budget,
                                                         std::size_t statement_cache_size) {
    return open(std::move(ex), std::string{connstr}, cleanup_budget, statement_cache_size);
}

// Non-blockingly establishes a connection: PQconnectStart followed by
// PQconnectPoll driven off the socket until it reports OK or FAILED.
// On every exit path libpq owns the socket and the descriptor has let go of it.
pg_awaitable<async_connection> async_connection::open(executor_type ex, std::string connstr,
                                                      std::chrono::milliseconds cleanup_budget,
                                                      std::size_t statement_cache_size) {
    if (connstr.find('\0') != std::string::npos) {
        co_return std::unexpected(
            pg::error{"connection string contains an embedded NUL byte", pg::errc::invalid_argument});
    }

    PGconn *connection = PQconnectStart(connstr.c_str());
    if (connection == nullptr) {
        co_return std::unexpected(pg::error{"PQconnectStart returned null", pg::errc::connection_failure});
    }
    if (PQstatus(connection) == CONNECTION_BAD) {
        std::string msg = PQerrorMessage(connection);
        PQfinish(connection);
        co_return std::unexpected(pg::error{std::move(msg), pg::errc::connection_failure});
    }

    const int initial_fd = PQsocket(connection);
    if (initial_fd < 0) {
        std::string msg = PQerrorMessage(connection);
        PQfinish(connection);
        co_return std::unexpected(pg::error{std::move(msg), pg::errc::connection_failure});
    }

    detail::descriptor_observer connection_fd{ex};

    pg_expected<void> polled;
    try {
        polled = co_await poll_until_connected(connection, connection_fd);
    } catch (...) {
        // Cancellation unwinds through here; never let the descriptor close a
        // socket that libpq is about to close itself.
        connection_fd.detach();
        PQfinish(connection);
        throw;
    }

    connection_fd.detach();

    if (!polled) {
        PQfinish(connection);
        co_return std::unexpected(polled.error());
    }
    if (PQsetnonblocking(connection, 1) != 0) {
        std::string msg = PQerrorMessage(connection);
        PQfinish(connection);
        co_return std::unexpected(pg::error{std::move(msg), pg::errc::connection_failure});
    }

    if (auto checked = check_date_style(connection); !checked) {
        PQfinish(connection);
        co_return std::unexpected(std::move(checked.error()));
    }

    co_return async_connection{connection, ex, cleanup_budget, statement_cache_size};
}

// ── Non-blocking query send ────────────────────────────────────────────────

// Enqueues a parameterised query. The query may still be sitting in libpq's
// output buffer when this returns; receive() flushes before it waits for input.
pg_expected<void> async_connection::send_query(std::string_view sql, std::span<const char *const> params) {
    if (sql.find('\0') != std::string_view::npos) {
        return std::unexpected(pg::error{"SQL command contains an embedded NUL byte", pg::errc::invalid_argument});
    }
    if (auto ready = check_ready(); !ready) {
        return ready;
    }

    // string_view carries no NUL-terminator guarantee; passing sql.data()
    // straight to libpq would read past the end of the view.
    const std::string sql_str{sql};

    return finish_send(PQsendQueryParams(pg_conn_, sql_str.c_str(), static_cast<int>(params.size()),
                                         nullptr,       // paramTypes: let server infer
                                         params.data(), // paramValues: null-terminated strings
                                         nullptr,       // paramLengths: text mode, not needed
                                         nullptr,       // paramFormats: text mode (0)
                                         0));           // resultFormat: text
}

pg_expected<void> async_connection::check_ready() {
    if (pg_conn_ == nullptr) {
        return std::unexpected(pg::error{"send_query on moved-from connection", pg::errc::invalid_state});
    }
    if (transport_failed_) {
        return std::unexpected(pg::error{"send_query on failed transport", pg::errc::connection_failure});
    }
    if (PQstatus(pg_conn_) != CONNECTION_OK) {
        transport_failed_ = true;
        return std::unexpected(pg::error{PQerrorMessage(pg_conn_), pg::errc::connection_failure});
    }
    if (query_in_progress_) {
        return std::unexpected(pg::error{"another command is already in progress", pg::errc::invalid_state});
    }
    return {};
}

pg_expected<void> async_connection::finish_send(int rc) {
    if (rc == 0) {
        if (PQstatus(pg_conn_) != CONNECTION_OK) {
            transport_failed_ = true;
            return std::unexpected(pg::error{PQerrorMessage(pg_conn_), pg::errc::connection_failure});
        }
        if (PQisBusy(pg_conn_) != 0) {
            return std::unexpected(pg::error{PQerrorMessage(pg_conn_), pg::errc::invalid_state});
        }
        return std::unexpected(pg::error{PQerrorMessage(pg_conn_), pg::errc::unknown});
    }
    query_in_progress_ = true;
    return {}; // success
}

// ── Output flush ───────────────────────────────────────────────────────────

// Drives libpq's output buffer empty. On a non-blocking connection
// PQsendQueryParams can return before the whole query reaches the socket; a
// query left half-sent would never produce a reply to wait for.
pg_awaitable<void> async_connection::flush() {
    for (;;) {
        const int rc = PQflush(pg_conn_);
        if (rc == 0) {
            co_return pg_expected<void>{};
        }
        if (rc < 0) {
            transport_failed_ = true;
            co_return std::unexpected(pg::error{PQerrorMessage(pg_conn_), pg::errc::connection_failure});
        }

        auto ready = co_await detail::wait_read_or_write(conn_fd_);
        if (!ready) {
            if (ready.error() != asio::error::operation_aborted) {
                transport_failed_ = true;
            }
            co_return std::unexpected(pg::error{ready.error().message(), pg::errc::connection_failure});
        }
        if (*ready == detail::descriptor_readiness::read && PQconsumeInput(pg_conn_) == 0) {
            transport_failed_ = true;
            co_return std::unexpected(pg::error{PQerrorMessage(pg_conn_), pg::errc::connection_failure});
        }
    }
}

// ── Result receive loop ────────────────────────────────────────────────────

// Returns the next result, or nullopt once the stream is exhausted. Callers
// must keep calling until nullopt: leaving the terminating sentinel unread
// leaves the connection unusable for the next query.
pg_awaitable<std::optional<pg::result>> async_connection::receive() {
    if (pg_conn_ == nullptr) {
        co_return std::unexpected(pg::error{"receive on moved-from connection", pg::errc::invalid_state});
    }
    if (transport_failed_) {
        co_return std::unexpected(pg::error{"receive on failed transport", pg::errc::connection_failure});
    }

    if (auto flushed = co_await flush(); !flushed) {
        co_return std::unexpected(flushed.error());
    }

    for (;;) {
        // Consume what libpq has already buffered before touching the socket.
        // A result and its terminating sentinel usually arrive in the same read,
        // so waiting for readability first would block until the *next* query
        // produced traffic — that is, forever.
        if (PQisBusy(pg_conn_) == 0) {
            PGresult *raw = PQgetResult(pg_conn_);
            if (raw == nullptr) {
                query_in_progress_ = false;
                co_return std::optional<pg::result>{}; // end of results
            }

            auto wrapped = wrap_result(raw);
            if (!wrapped) {
                if (wrapped.error().code == pg::errc::connection_failure) {
                    transport_failed_ = true;
                }
                co_return std::unexpected(wrapped.error());
            }
            co_return std::optional<pg::result>{std::move(*wrapped)};
        }

        auto [ec] = co_await conn_fd_.async_wait(asio::posix::stream_descriptor::wait_read,
                                                 asio::as_tuple(asio::use_awaitable));
        if (ec) {
            if (ec != asio::error::operation_aborted) {
                transport_failed_ = true;
            }
            co_return std::unexpected(pg::error{ec.message(), pg::errc::connection_failure});
        }
        if (PQconsumeInput(pg_conn_) == 0) {
            transport_failed_ = true;
            co_return std::unexpected(pg::error{PQerrorMessage(pg_conn_), pg::errc::connection_failure});
        }
    }
}

// ── Convenience execute ────────────────────────────────────────────────────

// Sends a query and consumes the whole result stream, returning the last
// non-null result. Multi-statement queries produce several results; use
// send_query + receive() directly if every one of them matters.
pg_awaitable<pg::result> async_connection::execute(std::string_view sql, std::span<const char *const> params) {
    auto query = send_query(sql, params);
    if (!query) {
        co_return std::unexpected(query.error());
    }
    co_return co_await collect_result();
}

pg_awaitable<pg::result> async_connection::collect_result() {
    std::optional<pg::result> last;
    std::optional<pg::error> failure;

    for (;;) {
        auto result = co_await receive();
        if (!result) {
            if (failure) {
                break;
            }
            failure = result.error();
            if (failure->code == pg::errc::connection_failure) {
                break;
            }
            continue;
        }
        if (!result->has_value()) {
            break; // end of stream
        }
        last = std::move(**result);
    }

    if (failure) {
        co_return std::unexpected(std::move(*failure));
    }
    if (!last) {
        co_return std::unexpected(pg::error{"no result returned", pg::errc::unknown});
    }
    co_return std::move(*last);
}

// ── Prepared statements ────────────────────────────────────────────────────

pg_awaitable<pg::result> async_connection::execute_prepared(std::string_view sql, std::span<const char *const> params) {
    // A moved-from or invalidated connection has no cache; execute() reports it.
    if (!statements_ || !statements_->enabled()) {
        co_return co_await execute(sql, params);
    }

    if (const auto *cached = statements_->find(sql); cached != nullptr) {
        auto result = co_await run_statement(*cached, params);
        if (result) {
            co_return result;
        }
        const bool outdated = is_outdated_statement(result.error());
        if (outdated || may_be_outdated_statement(result.error())) {
            statements_->discard(sql);
        }
        if (!outdated || !transaction_idle()) {
            co_return result;
        }
        // The failed command was rolled back, so running it again is safe. The
        // error may also come from the query itself: then it fails again below,
        // and is returned.
    }

    auto name = co_await prepare(sql);
    if (!name) {
        co_return std::unexpected(std::move(name.error()));
    }
    co_return co_await run_statement(std::move(*name), params);
}

pg_awaitable<std::string> async_connection::prepare(std::string_view sql) {
    if (sql.find('\0') != std::string_view::npos) {
        co_return std::unexpected(pg::error{"SQL command contains an embedded NUL byte", pg::errc::invalid_argument});
    }
    if (auto closed = co_await close_abandoned_statements(); !closed) {
        co_return std::unexpected(std::move(closed.error()));
    }
    if (auto ready = check_ready(); !ready) {
        co_return std::unexpected(std::move(ready.error()));
    }

    const std::string sql_str{sql};
    auto name = statements_->begin_prepare();
    // nParams 0: let the server infer every parameter type, as execute() does.
    if (auto sent = finish_send(PQsendPrepare(pg_conn_, name.c_str(), sql_str.c_str(), 0, nullptr)); !sent) {
        co_return std::unexpected(std::move(sent.error()));
    }
    // Until this succeeds the name stays listed as abandoned. Closing a statement
    // that the server does not have is not an error.
    if (auto prepared = co_await collect_result(); !prepared) {
        co_return std::unexpected(std::move(prepared.error()));
    }
    statements_->finish_prepare(sql, name);
    co_return std::move(name);
}

pg_awaitable<void> async_connection::close_abandoned_statements() {
    while (const auto *abandoned = statements_->next_abandoned()) {
        if (auto ready = check_ready(); !ready) {
            co_return std::unexpected(std::move(ready.error()));
        }
        const std::string name{*abandoned};
        if (auto sent = finish_send(PQsendClosePrepared(pg_conn_, name.c_str())); !sent) {
            co_return std::unexpected(std::move(sent.error()));
        }
        if (auto closed = co_await collect_result(); !closed) {
            co_return std::unexpected(std::move(closed.error()));
        }
        statements_->forget_abandoned(name);
    }
    co_return pg_expected<void>{};
}

pg_awaitable<pg::result> async_connection::run_statement(std::string name, std::span<const char *const> params) {
    if (auto ready = check_ready(); !ready) {
        co_return std::unexpected(std::move(ready.error()));
    }
    auto sent = finish_send(PQsendQueryPrepared(pg_conn_, name.c_str(), static_cast<int>(params.size()), params.data(),
                                                nullptr, // paramLengths: text mode, not needed
                                                nullptr, // paramFormats: text mode (0)
                                                0));     // resultFormat: text
    if (!sent) {
        co_return std::unexpected(std::move(sent.error()));
    }
    co_return co_await collect_result();
}

// ── Status helpers ─────────────────────────────────────────────────────────

bool async_connection::is_alive() const noexcept {
    /*
     * Returns true if the underlying PGconn is in CONNECTION_OK state.
     *
     */
    return pg_conn_ != nullptr && !transport_failed_ && PQstatus(pg_conn_) == CONNECTION_OK;
}

bool async_connection::is_reusable() const noexcept {
    return pg_conn_ != nullptr && !transport_failed_ && !query_in_progress_ && PQstatus(pg_conn_) == CONNECTION_OK &&
           PQtransactionStatus(pg_conn_) == PQTRANS_IDLE;
}

bool async_connection::is_nonblocking() const noexcept {
    return pg_conn_ != nullptr && PQisnonblocking(pg_conn_) != 0;
}

bool async_connection::transaction_aborted() const noexcept {
    return pg_conn_ != nullptr && PQtransactionStatus(pg_conn_) == PQTRANS_INERROR;
}

bool async_connection::transaction_idle() const noexcept {
    return pg_conn_ != nullptr && PQtransactionStatus(pg_conn_) == PQTRANS_IDLE;
}

int async_connection::socket_fd() const noexcept {
    /*
     * Returns the raw OS file descriptor of the server connection socket.
     */
    return pg_conn_ != nullptr ? PQsocket(pg_conn_) : -1;
}

int async_connection::backend_pid() const noexcept {
    /*
     * Returns the server-side process ID of the PostgreSQL backend.
     *
     */
    return pg_conn_ != nullptr ? PQbackendPID(pg_conn_) : 0;
}

// ── Cancellation ───────────────────────────────────────────────────────────

pg_awaitable<void> async_connection::request_cancel() {
    if (pg_conn_ == nullptr) {
        co_return std::unexpected(pg::error{"request_cancel on moved-from connection", pg::errc::invalid_state});
    }

    cancel_connection_handle cancel{PQcancelCreate(pg_conn_)};
    if (!cancel) {
        co_return std::unexpected(pg::error{"PQcancelCreate returned null", pg::errc::unknown});
    }
    if (PQcancelStart(cancel.get()) == 0) {
        co_return std::unexpected(pg::error{PQcancelErrorMessage(cancel.get()), pg::errc::connection_failure});
    }

    detail::descriptor_observer cancel_socket{executor_};
    auto wait_type = asio::posix::stream_descriptor::wait_write;

    for (;;) {
        const int socket = PQcancelSocket(cancel.get());
        if (socket < 0) {
            co_return std::unexpected(pg::error{PQcancelErrorMessage(cancel.get()), pg::errc::connection_failure});
        }

        if (auto assign_error = cancel_socket.mirror(socket); assign_error) {
            co_return std::unexpected(pg::error{assign_error.message(), pg::errc::connection_failure});
        }

        auto wait_error = co_await cancel_socket.wait(wait_type);
        if (wait_error) {
            co_return std::unexpected(pg::error{wait_error.message(), pg::errc::connection_failure});
        }

        const auto status = PQcancelPoll(cancel.get());
        if (status == PGRES_POLLING_OK) {
            co_return pg_expected<void>{};
        }
        if (status == PGRES_POLLING_FAILED) {
            co_return std::unexpected(pg::error{PQcancelErrorMessage(cancel.get()), pg::errc::connection_failure});
        }
        if (status == PGRES_POLLING_READING) {
            wait_type = asio::posix::stream_descriptor::wait_read;
        } else if (status == PGRES_POLLING_WRITING) {
            wait_type = asio::posix::stream_descriptor::wait_write;
        }
    }
}

void async_connection::invalidate() noexcept {
    cleanup();
}

std::chrono::milliseconds async_connection::cleanup_budget() const noexcept {
    return cleanup_budget_;
}

// ── Internal result wrapping ───────────────────────────────────────────────

pg_expected<pg::result> async_connection::wrap_result(PGresult *raw) {
    /*
     * IMPLEMENTATION GUIDE:
     *
     * What this does:
     *   Converts a raw PGresult* into expected<result, error>, taking ownership
     *   of the pointer and handling all ExecStatusType codes.
     *
     * Step 1 — If raw == nullptr:
     *             return std::unexpected(pg::error{pg::errc::unknown, "null result"});
     * Step 2 — ExecStatusType status = PQresultStatus(raw).
     * Step 3 — If status == PGRES_COMMAND_OK || status == PGRES_TUPLES_OK:
     *             Construct pg::result using the detail::result_handle_adopter pattern
     *             (or whatever internal construction mechanism Phase 1 exposes).
     *             Return the result wrapped in expected.
     * Step 4 — Otherwise (error status):
     *             const char* sqlstate = PQresultErrorField(raw, PG_DIAG_SQLSTATE);
     *             std::string msg      = PQresultErrorMessage(raw);
     *             PQclear(raw);
     *             pg::errc code = sqlstate
     *                 ? pg::sqlstate_to_errc(sqlstate)
     *                 : pg::errc::unknown;
     *             return std::unexpected(pg::error{code, std::move(msg), sqlstate ? sqlstate : ""});
     *
     * Key types involved:
     *   - ExecStatusType: PGRES_COMMAND_OK, PGRES_TUPLES_OK, PGRES_FATAL_ERROR, etc.
     *   - pg::sqlstate_to_errc: maps SQLSTATE string to pg::errc (atlas/pg/error.hpp)
     *   - pg::detail::result_handle_adopter: internal friend for result construction
     *
     * Preconditions:
     *   - Caller does NOT call PQclear(raw); this function takes ownership.
     *
     * Postconditions:
     *   - raw has been consumed: wrapped in result on success, PQclear'd on error.
     *
     * Pitfalls:
     *   - PGRES_EMPTY_QUERY means no query was sent (not necessarily a fatal error).
     *   - PGRES_NONFATAL_ERROR is a warning; treat as success or log and skip.
     *   - Must PQclear(raw) in all error paths to avoid memory leaks.
     *
     * Hint:
     *   pg::detail::make_result_error() builds the error shared with pg::connection.
     *   pg::detail::result_handle_adopter is declared as a friend of pg::result.
     */
    if (raw == nullptr) {
        return std::unexpected(pg::error{"null result", pg::errc::unknown});
    }
    ExecStatusType status = PQresultStatus(raw);
    pg::detail::result_handle result_handle{raw};
    const auto disposition = detail::classify_async_result(status);
    if (disposition == detail::async_result_disposition::success) {
        return pg::detail::result_handle_adopter::make(std::move(result_handle), current_date_style(pg_conn_));
    }
    if (disposition == detail::async_result_disposition::unsupported_copy) {
        result_handle.reset();
        cleanup();
        return std::unexpected(
            pg::error{"COPY protocol is not supported by async_connection", pg::errc::invalid_state});
    }

    return std::unexpected(pg::detail::make_result_error(result_handle.get()));
}

} // namespace atlas
