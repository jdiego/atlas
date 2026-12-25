#pragma once

#include "atlas/async/async_connection.hpp"
#include "atlas/async/pool_config.hpp"
#include "atlas/async/transaction_options.hpp"
#include "atlas/pg/error.hpp"
#include "atlas/pg/result.hpp"

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/awaitable.hpp>

#include <chrono>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string_view>

namespace atlas {

namespace asio = boost::asio;

class transaction;
class pool;

namespace detail {

// Shared pool state: the connection vector, the free list, the waiter queue and
// the strand that serialises them. Held by the pool, by every outstanding lease
// and by any detached work the pool spawns, so none of them can outlive it.
struct pool_state;
struct pool_test_access;

} // namespace detail

// RAII connection lease — returns the connection to the pool on destruction.
class pool_connection {
public:
    pool_connection(const pool_connection &) = delete;
    pool_connection &operator=(const pool_connection &) = delete;
    pool_connection(pool_connection &&) noexcept;
    pool_connection &operator=(pool_connection &&) noexcept;

    // Returns the connection to the pool if this lease still holds one.
    ~pool_connection();

    [[nodiscard]] std::expected<void, pg::error> send_query(std::string_view sql, std::span<const char *const> params);

    [[nodiscard]] asio::awaitable<std::expected<std::optional<pg::result>, pg::error>> receive();

    // Keeps references: `sql`, `params`, the values they point to and this object
    // must stay alive until the awaitable finishes.
    [[nodiscard]] asio::awaitable<std::expected<pg::result, pg::error>> execute(std::string_view sql,
                                                                                std::span<const char *const> params);

    // As execute(), with the same references, reusing a statement prepared on this
    // connection. See async_connection::execute_prepared.
    [[nodiscard]] pg_awaitable<pg::result> execute_prepared(std::string_view sql, std::span<const char *const> params);

    // Asks the server to abort the query currently in flight. Cancelling the
    // awaitable alone leaves the query running server-side.
    [[nodiscard]] pg_awaitable<void> request_cancel();

    void invalidate() noexcept;

    // The pool's pool_config::cleanup_budget, so with_timeout bounds its
    // cleanup by the value configured once rather than one passed per call.
    [[nodiscard]] std::chrono::milliseconds cleanup_budget() const noexcept;

    [[nodiscard]] bool is_alive() const noexcept;
    [[nodiscard]] bool transaction_aborted() const noexcept;
    // True once the server reports that no transaction is open.
    [[nodiscard]] bool transaction_idle() const noexcept;

private:
    friend class pool;
    pool_connection(async_connection *conn, std::shared_ptr<detail::pool_state> owner) noexcept;

    async_connection *conn_ = nullptr;
    std::shared_ptr<detail::pool_state> owner_;
};

// Async connection pool with strand serialisation and backpressure.
class pool {
public:
    explicit pool(executor_type ex, pool_config cfg);
    ~pool();

    pool(const pool &) = delete;
    pool &operator=(const pool &) = delete;

    // Acquires a free connection. Suspends the coroutine if none are available
    // until one is released. Respects pool_config::timeout.
    [[nodiscard]] asio::awaitable<std::expected<pool_connection, pg::error>> acquire();

    // Acquires a connection, sends BEGIN with the given options, and returns a
    // transaction.
    [[nodiscard]] asio::awaitable<std::expected<transaction, pg::error>> begin(transaction_options options = {});

    // Convenience: acquire + execute + release.
    // Keeps references: `sql`, `params`, the values they point to and this pool
    // must stay alive until the awaitable finishes.
    [[nodiscard]] asio::awaitable<std::expected<pg::result, pg::error>> execute(std::string_view sql,
                                                                                std::span<const char *const> params);

    // Convenience: acquire + execute_prepared + release. Keeps the same
    // references as execute().
    [[nodiscard]] pg_awaitable<pg::result> execute_prepared(std::string_view sql, std::span<const char *const> params);

    [[nodiscard]] std::size_t size() const noexcept;      // currently usable connections
    [[nodiscard]] std::size_t available() const noexcept; // free connections

private:
    friend struct detail::pool_test_access;

    std::shared_ptr<detail::pool_state> state_;
};

} // namespace atlas
