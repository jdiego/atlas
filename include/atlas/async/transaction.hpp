#pragma once

#include "atlas/async/pool.hpp"
#include "atlas/pg/error.hpp"
#include "atlas/pg/result.hpp"

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/awaitable.hpp>

#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace atlas {

namespace asio = boost::asio;

// executor_type forward-declared; defined in async_connection.hpp.
using executor_type = asio::any_io_executor;

class transaction {
public:
    transaction(const transaction &) = delete;
    transaction &operator=(const transaction &) = delete;
    transaction(transaction &&) noexcept;
    transaction &operator=(transaction &&) noexcept;

    // If active: fire-and-forget a rollback that owns the connection lease.
    // Prevents leaving dangling server-side transactions on scope exit.
    ~transaction();

    // Sends COMMIT and releases the connection lease once PostgreSQL has ended
    // the transaction, which it also does when COMMIT fails, as for a
    // serialization failure or a deferred constraint.
    [[nodiscard]] asio::awaitable<std::expected<void, pg::error>> commit();

    // Sends ROLLBACK and propagates errors. Marks the transaction finished only
    // after the server acknowledges it.
    [[nodiscard]] asio::awaitable<std::expected<void, pg::error>> rollback();

    // False once the transaction has ended: every other call then returns
    // invalid_state.
    [[nodiscard]] bool is_active() const noexcept;

    // Executes a query within this open transaction.
    // Keeps references: `sql`, `params` and the values they point to must stay
    // alive until the awaitable finishes, and so must this object, unmoved.
    [[nodiscard]] asio::awaitable<std::expected<pg::result, pg::error>> execute(std::string_view sql,
                                                                                std::span<const char *const> params);

    // As execute(), with the same references, reusing a statement prepared on this
    // connection. See async_connection::execute_prepared.
    [[nodiscard]] pg_awaitable<pg::result> execute_prepared(std::string_view sql, std::span<const char *const> params);

    // Sends SAVEPOINT <name>. This and the two functions below copy `name` before
    // they return; this object must stay alive, unmoved, until the awaitable
    // finishes.
    [[nodiscard]] asio::awaitable<std::expected<void, pg::error>> savepoint(std::string_view name);

    // Sends ROLLBACK TO SAVEPOINT <name>.
    [[nodiscard]] asio::awaitable<std::expected<void, pg::error>> rollback_to(std::string_view name);

    // Sends RELEASE SAVEPOINT <name>.
    [[nodiscard]] asio::awaitable<std::expected<void, pg::error>> release_savepoint(std::string_view name);

private:
    friend class pool;
    explicit transaction(pool_connection conn, executor_type ex);

    enum class state { active, finished };

    std::optional<pool_connection> conn_;
    executor_type ex_;
    state state_ = state::active;

    [[nodiscard]] auto active_connection() -> std::expected<pool_connection *, pg::error>;
    void finish() noexcept;

    // Sends a savepoint statement, or returns why it could not be built. A
    // transaction that has ended is reported first.
    [[nodiscard]] pg_awaitable<void> run_savepoint(pg_expected<std::string> statement);
};

} // namespace atlas
