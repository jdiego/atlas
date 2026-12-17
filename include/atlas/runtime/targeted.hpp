#pragma once

#include "atlas/async/async_connection.hpp"
#include "atlas/query/predicate.hpp"
#include "atlas/query/remove.hpp"
#include "atlas/query/update.hpp"
#include "atlas/schema/mapping.hpp"

#include <cstdint>
#include <expected>
#include <type_traits>
#include <utility>

namespace atlas {

// What a targeted statement applies to. It starts unset, and execute() does not
// compile until the caller chooses, so a forgotten filter cannot reach the
// database.
enum class statement_scope : std::uint8_t { unset, filtered, all_rows };

namespace detail {

// Whether a command may use the prepared statement cache. A targeted statement
// may not: it returns no columns, so after a schema change PostgreSQL could not
// tell that its parameters still have the old types, and would convert values to
// them without an error.
enum class statement_reuse : std::uint8_t { cached, never };

// Takes the pending result by value, so the awaitable owns its SQL and
// parameters and does not refer to the statement that produced them.
[[nodiscard]] inline auto read_affected_rows(pg_awaitable<pg::result> pending) -> pg_awaitable<std::uint64_t> {
    auto result = co_await std::move(pending);
    if (!result) {
        co_return std::unexpected(result.error());
    }
    co_return result->affected_rows();
}

} // namespace detail

// An UPDATE of any number of rows, bound to the session or transaction that runs
// it. Create one with session::update<Entity>() or
// session_transaction::update<Entity>().
//
// Nothing is sent until the awaitable returned by execute() is awaited. That
// awaitable may outlive this object, but not its owner.
template <mapped_entity Entity, typename Owner, typename Query, statement_scope Scope = statement_scope::unset>
class entity_update {
public:
    // Assigns a value, or another column of Entity. A nullable column also takes
    // std::nullopt. V defaults to T so that .set(&Entity::member, {}) works.
    template <typename T, typename V = T>
    [[nodiscard]] auto set(T Entity::*column, V &&value) && {
        return rebind<Scope>(std::move(query_).set(column, std::forward<V>(value)));
    }

    // Calling it again narrows the statement: both predicates must hold.
    template <is_predicate Predicate>
    [[nodiscard]] auto where(Predicate &&predicate) && {
        static_assert(Scope != statement_scope::all_rows, "where() and all_rows() exclude each other");
        return rebind<statement_scope::filtered>(std::move(query_).where(std::forward<Predicate>(predicate)));
    }

    // Asks for every row of the table to change.
    [[nodiscard]] auto all_rows() && {
        static_assert(Scope != statement_scope::filtered, "where() and all_rows() exclude each other");
        return rebind<statement_scope::all_rows>(std::move(query_));
    }

    // The number of rows updated. Matching no row is a success.
    [[nodiscard]] auto execute() && -> pg_awaitable<std::uint64_t> {
        static_assert(Scope != statement_scope::unset, "execute() needs .where(...) or .all_rows()");
        return detail::read_affected_rows(owner_->run(query_.to_command(make_schema<Entity>()), detail::statement_reuse::never));
    }

private:
    friend Owner;
    template <mapped_entity, typename, typename, statement_scope>
    friend class entity_update;

    entity_update(Owner &owner, Query query) : owner_{&owner}, query_{std::move(query)} {
    }

    template <statement_scope NewScope, typename NewQuery>
    [[nodiscard]] auto rebind(NewQuery query) const -> entity_update<Entity, Owner, NewQuery, NewScope> {
        return {*owner_, std::move(query)};
    }

    Owner *owner_;
    Query query_;
};

// A DELETE of any number of rows. As entity_update, from
// session::remove<Entity>() or session_transaction::remove<Entity>().
template <mapped_entity Entity, typename Owner, typename Query, statement_scope Scope = statement_scope::unset>
class entity_remove {
public:
    // Calling it again narrows the statement: both predicates must hold.
    template <is_predicate Predicate>
    [[nodiscard]] auto where(Predicate &&predicate) && {
        static_assert(Scope != statement_scope::all_rows, "where() and all_rows() exclude each other");
        return rebind<statement_scope::filtered>(std::move(query_).where(std::forward<Predicate>(predicate)));
    }

    // Asks for every row of the table to be deleted.
    [[nodiscard]] auto all_rows() && {
        static_assert(Scope != statement_scope::filtered, "where() and all_rows() exclude each other");
        return rebind<statement_scope::all_rows>(std::move(query_));
    }

    // The number of rows deleted. Matching no row is a success.
    [[nodiscard]] auto execute() && -> pg_awaitable<std::uint64_t> {
        static_assert(Scope != statement_scope::unset, "execute() needs .where(...) or .all_rows()");
        return detail::read_affected_rows(owner_->run(query_.to_command(make_schema<Entity>()), detail::statement_reuse::never));
    }

private:
    friend Owner;
    template <mapped_entity, typename, typename, statement_scope>
    friend class entity_remove;

    entity_remove(Owner &owner, Query query) : owner_{&owner}, query_{std::move(query)} {
    }

    template <statement_scope NewScope, typename NewQuery>
    [[nodiscard]] auto rebind(NewQuery query) const -> entity_remove<Entity, Owner, NewQuery, NewScope> {
        return {*owner_, std::move(query)};
    }

    Owner *owner_;
    Query query_;
};

} // namespace atlas
