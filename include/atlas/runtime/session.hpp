#pragma once

#include "atlas/runtime/crud.hpp"
#include "atlas/runtime/database.hpp"
#include "atlas/runtime/select.hpp"
#include "atlas/runtime/statement_reuse.hpp"
#include "atlas/runtime/targeted.hpp"

#include <cstddef>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace atlas {

class session_transaction;

namespace detail {

[[nodiscard]] inline auto parameter_views(const sql_parameters &parameters) -> std::vector<const char *> {
    std::vector<const char *> views;
    views.reserve(parameters.size());
    for (const auto &parameter : parameters) {
        views.push_back(parameter ? parameter->c_str() : nullptr);
    }
    return views;
}

template<typename Executor>
[[nodiscard]] auto execute_command(Executor &executor, sql_command &command,
                                   statement_reuse reuse = statement_reuse::cached) -> pg_awaitable<pg::result> {
    const auto views = parameter_views(command.parameters);
    const std::span<const char *const> parameters{views.data(), views.size()};
    if (reuse == statement_reuse::never) {
        co_return co_await executor.execute(command.sql, parameters);
    }
    co_return co_await executor.execute_prepared(command.sql, parameters);
}

[[nodiscard]] inline auto row_count_error(std::string operation, std::size_t rows) -> pg::error {
    return pg::error{std::move(operation) + " returned " + std::to_string(rows) + " rows",
                     pg::errc::multiple_rows};
}

// The functions below finish the operations of session and session_transaction.
// Like read_affected_rows(), each takes the pending result by value, so the
// awaitable owns its SQL and parameters and does not refer to the entity or the
// key that they came from.

template <typename Entity>
[[nodiscard]] auto read_inserted(pg_awaitable<pg::result> pending) -> pg_awaitable<Entity> {
    auto result = co_await std::move(pending);
    if (!result) {
        co_return std::unexpected(result.error());
    }
    if (result->rows() != 1) {
        co_return std::unexpected(row_count_error("insert", result->rows()));
    }

    auto decoded = decode_row<Entity>(*result, 0, mapping_of<Entity>());
    if (!decoded) {
        co_return std::unexpected(decoded.error());
    }
    co_return std::move(*decoded);
}

template <typename Entity>
[[nodiscard]] auto read_found(pg_awaitable<pg::result> pending) -> pg_awaitable<std::optional<Entity>> {
    auto result = co_await std::move(pending);
    if (!result) {
        co_return std::unexpected(result.error());
    }
    if (result->rows() == 0) {
        co_return std::optional<Entity>{};
    }
    if (result->rows() > 1) {
        co_return std::unexpected(row_count_error("find", result->rows()));
    }

    auto decoded = decode_row<Entity>(*result, 0, mapping_of<Entity>());
    if (!decoded) {
        co_return std::unexpected(decoded.error());
    }
    co_return std::optional<Entity>{std::move(*decoded)};
}

template <typename Entity>
[[nodiscard]] auto require_found(pg_awaitable<std::optional<Entity>> pending) -> pg_awaitable<Entity> {
    auto found = co_await std::move(pending);
    if (!found) {
        co_return std::unexpected(found.error());
    }
    if (!*found) {
        co_return std::unexpected(pg::error{"entity was not found", pg::errc::not_found});
    }
    co_return std::move(**found);
}

[[nodiscard]] inline auto require_updated(pg_awaitable<pg::result> pending) -> pg_awaitable<void> {
    auto result = co_await std::move(pending);
    if (!result) {
        co_return std::unexpected(result.error());
    }
    if (result->rows() == 0) {
        co_return std::unexpected(pg::error{"entity to update was not found", pg::errc::not_found});
    }
    if (result->rows() > 1) {
        co_return std::unexpected(row_count_error("update", result->rows()));
    }
    co_return std::expected<void, pg::error>{};
}

[[nodiscard]] inline auto read_removed(pg_awaitable<pg::result> pending) -> pg_awaitable<bool> {
    auto result = co_await std::move(pending);
    if (!result) {
        co_return std::unexpected(result.error());
    }
    if (result->rows() > 1) {
        co_return std::unexpected(row_count_error("remove", result->rows()));
    }
    co_return result->rows() == 1;
}

// The typed operations of session and session_transaction, written once. Executor is
// the class that derives from this one, and its run() sends a statement.
//
// insert, find, get, update and remove read their argument before they return, so
// it may change or be destroyed after the call. Nothing is sent until the
// awaitable is awaited, and an argument that cannot be encoded is reported as its
// result.
template <typename Executor>
class session_operations {
public:
    template<mapped_entity Entity>
    [[nodiscard]] auto insert(const Entity &entity) -> pg_awaitable<Entity> {
        return read_inserted<Entity>(executor().run(make_insert_command(entity)));
    }

    template<mapped_entity Entity, typename Key>
    [[nodiscard]] auto find(const Key &key) -> pg_awaitable<std::optional<Entity>> {
        return read_found<Entity>(executor().run(make_find_command<Entity>(key)));
    }

    template<mapped_entity Entity, typename Key>
    [[nodiscard]] auto get(const Key &key) -> pg_awaitable<Entity> {
        return require_found<Entity>(find<Entity>(key));
    }

    template<mapped_entity Entity>
    [[nodiscard]] auto update(const Entity &entity) -> pg_awaitable<void> {
        return require_updated(executor().run(make_update_command(entity)));
    }

    template<mapped_entity Entity, typename Key>
    [[nodiscard]] auto remove(const Key &key) -> pg_awaitable<bool> {
        return read_removed(executor().run(make_remove_command<Entity>(key)));
    }

    template<mapped_entity Entity>
    [[nodiscard]] auto remove(const Entity &entity) -> pg_awaitable<bool> {
        return read_removed(executor().run(make_remove_command(entity)));
    }

    // Starts a query for whole entities, reading from the first. With more than
    // one, each has to be joined and a row is a std::tuple. See entity_select.
    template <mapped_source First, mapped_source... Rest>
    [[nodiscard]] auto select() {
        return start_entity_select<First, Rest...>(executor());
    }

    // Starts a query for a view, whose rows are filled from its binding. See
    // atlas/query/view.hpp, entity_select and select_without_from.
    template <mapped_view View>
        requires(!mapped_entity<View>)
    [[nodiscard]] auto select() {
        return start_view_select<View>(executor());
    }

    // Starts a query for columns and aggregates. One expression gives rows of its
    // type, several give a std::tuple. See entity_select and select_without_from.
    template<typename... Expressions>
        requires(sizeof...(Expressions) > 0)
    [[nodiscard]] auto select(Expressions &&...expressions) {
        return start_select(executor(), std::forward<Expressions>(expressions)...);
    }

    // Starts an UPDATE of the rows a filter matches. See entity_update.
    template<mapped_entity Entity>
    [[nodiscard]] auto update() {
        return entity_update<Entity, Executor, update_query<Entity>>{executor(), atlas::update<Entity>()};
    }

    // Starts a DELETE of the rows a filter matches. See entity_remove.
    template<mapped_entity Entity>
    [[nodiscard]] auto remove() {
        return entity_remove<Entity, Executor, remove_query<Entity>>{executor(), atlas::remove<Entity>()};
    }

private:
    friend Executor;

    session_operations() = default;

    [[nodiscard]] auto executor() noexcept -> Executor & {
        return static_cast<Executor &>(*this);
    }
};

} // namespace detail

// Runs typed operations on a database. They are in detail::session_operations,
// which also says when they read their arguments. The session and its database must
// stay alive until the awaitable of each operation finishes.
class session : public detail::session_operations<session> {
public:
    explicit session(database &database) noexcept : database_{&database} {
    }

    session(const session &) = delete;
    auto operator=(const session &) -> session & = delete;

    // Starts a transaction and pins the session to it. See transaction_options.
    [[nodiscard]] auto transaction(transaction_options options = {}) -> pg_awaitable<session_transaction>;

private:
    friend class session_transaction;
    friend class detail::session_operations<session>;
    template <mapped_entity, typename, typename, from_origin, typename>
    friend class entity_select;
    template<mapped_entity, typename, typename, statement_scope>
    friend class entity_update;
    template<mapped_entity, typename, typename, statement_scope>
    friend class entity_remove;

    // Runs a rendered query, or reports why it could not be rendered.
    [[nodiscard]] auto run(std::expected<sql_command, pg::error> command,
                           detail::statement_reuse reuse = detail::statement_reuse::cached)
        -> pg_awaitable<pg::result> {
        if (active_transaction_) {
            co_return std::unexpected(transaction_active_error());
        }
        if (!command) {
            co_return std::unexpected(command.error());
        }
        co_return co_await detail::execute_command(*database_, *command, reuse);
    }

    [[nodiscard]] static auto transaction_active_error() -> pg::error {
        return pg::error{"use the transaction handle while this session has an active transaction",
                         pg::errc::invalid_state};
    }

    database *database_;
    bool active_transaction_ = false;
};

// The operations of session, inside one transaction. Create it with
// session::transaction().
//
// Arguments are read as in session. The handle must stay alive, and must not be
// moved, until the awaitable of each operation finishes.
class session_transaction : public detail::session_operations<session_transaction> {
public:
    session_transaction(const session_transaction &) = delete;
    auto operator=(const session_transaction &) -> session_transaction & = delete;
    session_transaction(session_transaction &&other) noexcept
        : owner_{std::exchange(other.owner_, nullptr)}, transaction_{std::move(other.transaction_)} {
    }
    auto operator=(session_transaction &&) -> session_transaction & = delete;

    ~session_transaction() {
        finish_session_scope();
    }

    [[nodiscard]] auto commit() -> pg_awaitable<void> {
        auto result = co_await transaction_.commit();
        if (!transaction_.is_active()) {
            finish_session_scope();
        }
        co_return result;
    }

    [[nodiscard]] auto rollback() -> pg_awaitable<void> {
        auto result = co_await transaction_.rollback();
        finish_session_scope();
        co_return result;
    }

    // The savepoint operations copy `name` before they return.
    [[nodiscard]] auto savepoint(std::string_view name) -> pg_awaitable<void> {
        return transaction_.savepoint(name);
    }

    [[nodiscard]] auto rollback_to(std::string_view name) -> pg_awaitable<void> {
        return transaction_.rollback_to(name);
    }

    [[nodiscard]] auto release_savepoint(std::string_view name) -> pg_awaitable<void> {
        return transaction_.release_savepoint(name);
    }

private:
    friend class session;
    friend class detail::session_operations<session_transaction>;
    template <mapped_entity, typename, typename, from_origin, typename>
    friend class entity_select;
    template<mapped_entity, typename, typename, statement_scope>
    friend class entity_update;
    template<mapped_entity, typename, typename, statement_scope>
    friend class entity_remove;

    [[nodiscard]] auto run(std::expected<sql_command, pg::error> command,
                           detail::statement_reuse reuse = detail::statement_reuse::cached)
        -> pg_awaitable<pg::result> {
        if (!command) {
            co_return std::unexpected(command.error());
        }
        co_return co_await detail::execute_command(transaction_, *command, reuse);
    }

    session_transaction(session &owner, atlas::transaction transaction) noexcept
        : owner_{&owner}, transaction_{std::move(transaction)} {
    }

    void finish_session_scope() noexcept {
        if (owner_ != nullptr) {
            owner_->active_transaction_ = false;
            owner_ = nullptr;
        }
    }

    session *owner_;
    atlas::transaction transaction_;
};

inline auto session::transaction(transaction_options options) -> pg_awaitable<session_transaction> {
    if (active_transaction_) {
        co_return std::unexpected(transaction_active_error());
    }

    // Claim the session before suspending: another coroutine may ask for a
    // transaction, or issue CRUD, while BEGIN is still in flight. The claim is
    // dropped on every path that does not hand it to a session_transaction,
    // including cancellation.
    struct session_claim {
        explicit session_claim(bool &active) noexcept : active_{&active} {
            *active_ = true;
        }
        session_claim(const session_claim &) = delete;
        auto operator=(const session_claim &) -> session_claim & = delete;
        ~session_claim() {
            if (active_ != nullptr) {
                *active_ = false;
            }
        }
        void transfer() noexcept {
            active_ = nullptr;
        }

    private:
        bool *active_;
    };
    session_claim claim{active_transaction_};

    auto transaction = co_await database_->begin(options);
    if (!transaction) {
        co_return std::unexpected(transaction.error());
    }
    claim.transfer();
    co_return session_transaction{*this, std::move(*transaction)};
}

} // namespace atlas
