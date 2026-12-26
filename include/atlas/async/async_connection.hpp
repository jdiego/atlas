#pragma once

#include "atlas/async/pool_config.hpp"
#include "atlas/pg/error.hpp"
#include "atlas/pg/result.hpp"

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/posix/stream_descriptor.hpp>

#include <chrono>
#include <cstddef>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>

// Forward-declare the libpq opaque types to avoid pulling in libpq-fe.h in
// every translation unit that includes this header.
struct pg_conn;
using PGconn = pg_conn;
struct pg_result;
using PGresult = pg_result;

namespace atlas {

namespace asio = boost::asio;

using executor_type = asio::any_io_executor;

template <typename T>
using pg_expected = std::expected<T, pg::error>;

template <typename T>
using pg_awaitable = asio::awaitable<pg_expected<T>>;

namespace detail {

struct pool_state;
class statement_cache;

} // namespace detail

class async_connection {
public:
    // Non-blocking factory. Calls PQconnectStart then polls via
    // sd_.async_wait(wait_write/wait_read) + PQconnectPoll until done.
    // `cleanup_budget` bounds the post-timeout cancel-and-drain sequence; a
    // pool passes its own pool_config value down here, and likewise
    // `statement_cache_size`, the bound of execute_prepared()'s cache.
    // Copies `connstr` before it returns.
    [[nodiscard]] static pg_awaitable<async_connection>
    connect(executor_type executor, std::string_view connstr,
            std::chrono::milliseconds cleanup_budget = default_cleanup_budget,
            std::size_t statement_cache_size = default_statement_cache_size);

    async_connection(const async_connection &) = delete;
    async_connection &operator=(const async_connection &) = delete;
    async_connection(async_connection &&) noexcept;
    // Closes the connection it replaces. No coroutine may be suspended on that one:
    // cancel it first.
    async_connection &operator=(async_connection &&) noexcept;

    // Releases the stream_descriptor fd before calling PQfinish. No coroutine may be
    // suspended on the connection.
    ~async_connection();

    // Enqueues a parameterised query without blocking using PQsendQueryParams.
    // Returns immediately after enqueuing; call receive() for the result.
    [[nodiscard]] pg_expected<void> send_query(std::string_view sql, std::span<const char *const> params);

    // Waits for the next result.
    // Loop: PQisBusy → PQgetResult, waiting on the socket only when libpq has
    // nothing buffered. Returns nullopt at end of the result stream; callers
    // must keep calling until then or the connection cannot be reused.
    [[nodiscard]] pg_awaitable<std::optional<pg::result>> receive();

    // Convenience: send_query + loop receive() until nullopt.
    // Returns the last non-null result or an error.
    // Keeps references: `sql`, `params`, the values they point to and this object
    // must stay alive until the awaitable finishes.
    [[nodiscard]] pg_awaitable<pg::result> execute(std::string_view sql, std::span<const char *const> params);

    // As execute(), for a single command that will run again with the same text:
    // the server parses it once per connection. With a cache of size zero it is
    // execute(). It keeps the same references.
    //
    // A cached statement can go out of date, because the server fixes the types
    // of its parameters and results when it prepares it. When the server rejects
    // one (0A000, 26000 or class 42), it is prepared again and retried once, but
    // not inside a transaction, which is already aborted by then. So do not send
    // a CALL that commits: a retry would repeat what it committed. After a data
    // exception (class 22) the error is returned, and the next call prepares the
    // statement again.
    //
    // The server reports nothing when a parameter only loses precision, as when
    // its column changed from real to double precision. Return the columns that a
    // parameter is written to or compared with: the server then rejects the
    // outdated statement.
    [[nodiscard]] pg_awaitable<pg::result> execute_prepared(std::string_view sql, std::span<const char *const> params);

    [[nodiscard]] bool is_alive() const noexcept;
    [[nodiscard]] bool is_nonblocking() const noexcept;
    [[nodiscard]] bool transaction_aborted() const noexcept;
    // True once the server reports that no transaction is open.
    [[nodiscard]] bool transaction_idle() const noexcept;
    [[nodiscard]] int socket_fd() const noexcept;
    [[nodiscard]] int backend_pid() const noexcept;

    // Initiates server-side query cancellation through libpq's non-blocking
    // PGcancelConn state machine.
    [[nodiscard]] pg_awaitable<void> request_cancel();

    // Makes the connection reject further work. A pool replaces invalidated
    // connections when their lease is returned.
    void invalidate() noexcept;

    // How long with_timeout may spend cancelling and draining this connection
    // before giving up on it. Fixed when the connection is opened.
    [[nodiscard]] std::chrono::milliseconds cleanup_budget() const noexcept;

private:
    friend struct detail::pool_state;

    explicit async_connection(PGconn *raw, executor_type executor, std::chrono::milliseconds cleanup_budget,
                              std::size_t statement_cache_size);

    // connect(), with a connection string that the coroutine owns.
    [[nodiscard]] static pg_awaitable<async_connection> open(executor_type executor, std::string connstr,
                                                             std::chrono::milliseconds cleanup_budget,
                                                             std::size_t statement_cache_size);

    [[nodiscard]] bool is_reusable() const noexcept;

    PGconn *pg_conn_ = nullptr;
    asio::posix::stream_descriptor conn_fd_;
    executor_type executor_;
    std::chrono::milliseconds cleanup_budget_ = default_cleanup_budget;
    bool query_in_progress_ = false;
    bool transport_failed_ = false;
    std::unique_ptr<detail::statement_cache> statements_;

    // Whether a new command may be sent now, and why not.
    [[nodiscard]] pg_expected<void> check_ready();

    // Turns the return code of a PQsend* call into a result.
    [[nodiscard]] pg_expected<void> finish_send(int rc);

    // Reads the whole result stream of the command just sent. Returns the last
    // result, or the first error.
    [[nodiscard]] pg_awaitable<pg::result> collect_result();

    // Prepares `sql` on the server, records it and returns its name.
    [[nodiscard]] pg_awaitable<std::string> prepare(std::string_view sql);

    // Closes the statements that the cache no longer uses.
    [[nodiscard]] pg_awaitable<void> close_abandoned_statements();

    [[nodiscard]] pg_awaitable<pg::result> run_statement(std::string name, std::span<const char *const> params);

    // Takes ownership of raw and maps its status to expected<result, error>.
    // Handles all ExecStatusType values; always calls PQclear on error paths.
    [[nodiscard]] pg_expected<pg::result> wrap_result(PGresult *raw);

    // Empties libpq's output buffer while servicing read and write readiness.
    // receive() calls this first so a partially-sent query cannot deadlock.
    [[nodiscard]] pg_awaitable<void> flush();

    void cleanup() noexcept;
};

} // namespace atlas
