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

template<typename Entity, typename Executor>
[[nodiscard]] auto execute_insert(Executor &executor, const Entity &entity) -> pg_awaitable<Entity> {
    auto command = make_insert_command(entity);
    if (!command) {
        co_return std::unexpected(command.error());
    }
    auto result = co_await execute_command(executor, *command);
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

template<typename Entity, typename Key, typename Executor>
[[nodiscard]] auto execute_find(Executor &executor, const Key &key) -> pg_awaitable<std::optional<Entity>> {
    auto command = make_find_command<Entity>(key);
    if (!command) {
        co_return std::unexpected(command.error());
    }
    auto result = co_await execute_command(executor, *command);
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

template<typename Entity, typename Key, typename Executor>
[[nodiscard]] auto execute_get(Executor &executor, const Key &key) -> pg_awaitable<Entity> {
    auto found = co_await execute_find<Entity>(executor, key);
    if (!found) {
        co_return std::unexpected(found.error());
    }
    if (!*found) {
        co_return std::unexpected(pg::error{"entity was not found", pg::errc::not_found});
    }
    co_return std::move(**found);
}

template<typename Entity, typename Executor>
[[nodiscard]] auto execute_update(Executor &executor, const Entity &entity) -> pg_awaitable<void> {
    auto command = make_update_command(entity);
    if (!command) {
        co_return std::unexpected(command.error());
    }
    auto result = co_await execute_command(executor, *command);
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

template<typename Entity, typename Key, typename Executor>
[[nodiscard]] auto execute_remove(Executor &executor, const Key &key) -> pg_awaitable<bool> {
    auto command = make_remove_command<Entity>(key);
    if (!command) {
        co_return std::unexpected(command.error());
    }
    auto result = co_await execute_command(executor, *command);
    if (!result) {
        co_return std::unexpected(result.error());
    }
    if (result->rows() > 1) {
        co_return std::unexpected(row_count_error("remove", result->rows()));
    }
    co_return result->rows() == 1;
}

template<typename Entity, typename Executor>
[[nodiscard]] auto execute_remove_entity(Executor &executor, const Entity &entity) -> pg_awaitable<bool> {
    auto command = make_remove_command(entity);
    if (!command) {
        co_return std::unexpected(command.error());
    }
    auto result = co_await execute_command(executor, *command);
    if (!result) {
        co_return std::unexpected(result.error());
    }
    if (result->rows() > 1) {
        co_return std::unexpected(row_count_error("remove", result->rows()));
    }
    co_return result->rows() == 1;
}

} // namespace detail

class session {
public:
    explicit session(database &database) noexcept : database_{&database} {
    }

    session(const session &) = delete;
    auto operator=(const session &) -> session & = delete;

    template<mapped_entity Entity>
    [[nodiscard]] auto insert(const Entity &entity) -> pg_awaitable<Entity> {
        if (active_transaction_) {
            co_return std::unexpected(transaction_active_error());
        }
        co_return co_await detail::execute_insert(*database_, entity);
    }

    template<mapped_entity Entity, typename Key>
    [[nodiscard]] auto find(const Key &key) -> pg_awaitable<std::optional<Entity>> {
        if (active_transaction_) {
            co_return std::unexpected(transaction_active_error());
        }
        co_return co_await detail::execute_find<Entity>(*database_, key);
    }

    template<mapped_entity Entity, typename Key>
    [[nodiscard]] auto get(const Key &key) -> pg_awaitable<Entity> {
        if (active_transaction_) {
            co_return std::unexpected(transaction_active_error());
        }
        co_return co_await detail::execute_get<Entity>(*database_, key);
    }

    template<mapped_entity Entity>
    [[nodiscard]] auto update(const Entity &entity) -> pg_awaitable<void> {
        if (active_transaction_) {
            co_return std::unexpected(transaction_active_error());
        }
        co_return co_await detail::execute_update(*database_, entity);
    }

    template<mapped_entity Entity, typename Key>
    [[nodiscard]] auto remove(const Key &key) -> pg_awaitable<bool> {
        if (active_transaction_) {
            co_return std::unexpected(transaction_active_error());
        }
        co_return co_await detail::execute_remove<Entity>(*database_, key);
    }

    template<mapped_entity Entity>
    [[nodiscard]] auto remove(const Entity &entity) -> pg_awaitable<bool> {
        if (active_transaction_) {
            co_return std::unexpected(transaction_active_error());
        }
        co_return co_await detail::execute_remove_entity(*database_, entity);
    }

    // Starts a query for whole entities, reading from the first. With more than
    // one, each has to be joined and a row is a std::tuple. See entity_select.
    template <mapped_source First, mapped_source... Rest>
    [[nodiscard]] auto select() {
        return detail::start_entity_select<First, Rest...>(*this);
    }

    // Starts a query for a view, whose rows are filled from its binding. See
    // atlas/query/view.hpp, entity_select and select_without_from.
    template <mapped_view View>
        requires(!mapped_entity<View>)
    [[nodiscard]] auto select() {
        return detail::start_view_select<View>(*this);
    }

    // Starts a query for columns and aggregates. One expression gives rows of its
    // type, several give a std::tuple. See entity_select and select_without_from.
    template<typename... Expressions>
        requires(sizeof...(Expressions) > 0)
    [[nodiscard]] auto select(Expressions &&...expressions) {
        return detail::start_select(*this, std::forward<Expressions>(expressions)...);
    }

    // Starts an UPDATE of the rows a filter matches. See entity_update.
    template<mapped_entity Entity>
    [[nodiscard]] auto update() {
        return entity_update<Entity, session, update_query<Entity>>{*this, atlas::update<Entity>()};
    }

    // Starts a DELETE of the rows a filter matches. See entity_remove.
    template<mapped_entity Entity>
    [[nodiscard]] auto remove() {
        return entity_remove<Entity, session, remove_query<Entity>>{*this, atlas::remove<Entity>()};
    }

    // Starts a transaction and pins the session to it. See transaction_options.
    [[nodiscard]] auto transaction(transaction_options options = {}) -> pg_awaitable<session_transaction>;

private:
    friend class session_transaction;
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

class session_transaction {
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

    template<mapped_entity Entity>
    [[nodiscard]] auto insert(const Entity &entity) -> pg_awaitable<Entity> {
        co_return co_await detail::execute_insert(transaction_, entity);
    }

    template<mapped_entity Entity, typename Key>
    [[nodiscard]] auto find(const Key &key) -> pg_awaitable<std::optional<Entity>> {
        co_return co_await detail::execute_find<Entity>(transaction_, key);
    }

    template<mapped_entity Entity, typename Key>
    [[nodiscard]] auto get(const Key &key) -> pg_awaitable<Entity> {
        co_return co_await detail::execute_get<Entity>(transaction_, key);
    }

    template<mapped_entity Entity>
    [[nodiscard]] auto update(const Entity &entity) -> pg_awaitable<void> {
        co_return co_await detail::execute_update(transaction_, entity);
    }

    template<mapped_entity Entity, typename Key>
    [[nodiscard]] auto remove(const Key &key) -> pg_awaitable<bool> {
        co_return co_await detail::execute_remove<Entity>(transaction_, key);
    }

    template<mapped_entity Entity>
    [[nodiscard]] auto remove(const Entity &entity) -> pg_awaitable<bool> {
        co_return co_await detail::execute_remove_entity(transaction_, entity);
    }

    // Starts a query for whole entities, reading from the first. With more than
    // one, each has to be joined and a row is a std::tuple. See entity_select.
    template <mapped_source First, mapped_source... Rest>
    [[nodiscard]] auto select() {
        return detail::start_entity_select<First, Rest...>(*this);
    }

    // Starts a query for a view, whose rows are filled from its binding. See
    // atlas/query/view.hpp, entity_select and select_without_from.
    template <mapped_view View>
        requires(!mapped_entity<View>)
    [[nodiscard]] auto select() {
        return detail::start_view_select<View>(*this);
    }

    // Starts a query for columns and aggregates. One expression gives rows of its
    // type, several give a std::tuple. See entity_select and select_without_from.
    template<typename... Expressions>
        requires(sizeof...(Expressions) > 0)
    [[nodiscard]] auto select(Expressions &&...expressions) {
        return detail::start_select(*this, std::forward<Expressions>(expressions)...);
    }

    // Starts an UPDATE of the rows a filter matches. See entity_update.
    template<mapped_entity Entity>
    [[nodiscard]] auto update() {
        return entity_update<Entity, session_transaction, update_query<Entity>>{*this, atlas::update<Entity>()};
    }

    // Starts a DELETE of the rows a filter matches. See entity_remove.
    template<mapped_entity Entity>
    [[nodiscard]] auto remove() {
        return entity_remove<Entity, session_transaction, remove_query<Entity>>{*this, atlas::remove<Entity>()};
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
