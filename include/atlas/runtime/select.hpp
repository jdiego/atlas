#pragma once

#include "atlas/async/async_connection.hpp"
#include "atlas/postgres/codec.hpp"
#include "atlas/postgres/sql_command.hpp"
#include "atlas/query/select.hpp"
#include "atlas/schema/mapping.hpp"

#include <algorithm>
#include <cstddef>
#include <expected>
#include <optional>
#include <utility>
#include <vector>

namespace atlas {

namespace detail {

// These take the pending result by value, so a terminal's awaitable owns its
// SQL and parameters and does not refer to the query that produced them.

template<typename Entity>
[[nodiscard]] auto read_all(pg_awaitable<pg::result> pending) -> pg_awaitable<std::vector<Entity>> {
    auto result = co_await std::move(pending);
    if (!result) {
        co_return std::unexpected(result.error());
    }

    std::vector<Entity> entities;
    entities.reserve(result->rows());
    for (std::size_t row = 0; row < result->rows(); ++row) {
        auto entity = decode_row<Entity>(*result, row, mapping_of<Entity>());
        if (!entity) {
            co_return std::unexpected(entity.error());
        }
        entities.push_back(std::move(*entity));
    }
    co_return std::move(entities);
}

template<typename Entity>
[[nodiscard]] auto read_first(pg_awaitable<pg::result> pending) -> pg_awaitable<std::optional<Entity>> {
    auto result = co_await std::move(pending);
    if (!result) {
        co_return std::unexpected(result.error());
    }
    if (result->rows() == 0) {
        co_return std::optional<Entity>{};
    }

    auto entity = decode_row<Entity>(*result, 0, mapping_of<Entity>());
    if (!entity) {
        co_return std::unexpected(entity.error());
    }
    co_return std::optional<Entity>{std::move(*entity)};
}

template<typename Entity>
[[nodiscard]] auto read_one(pg_awaitable<pg::result> pending) -> pg_awaitable<Entity> {
    auto result = co_await std::move(pending);
    if (!result) {
        co_return std::unexpected(result.error());
    }
    if (result->rows() == 0) {
        co_return std::unexpected(pg::error{"one() matched no row", pg::errc::not_found});
    }
    if (result->rows() > 1) {
        co_return std::unexpected(pg::error{"one() matched more than one row", pg::errc::multiple_rows});
    }

    auto entity = decode_row<Entity>(*result, 0, mapping_of<Entity>());
    if (!entity) {
        co_return std::unexpected(entity.error());
    }
    co_return std::move(*entity);
}

} // namespace detail

// A query for whole entities, bound to the session or transaction that runs it.
// Create one with session::select<Entity>() or session_transaction::select<Entity>().
//
// Nothing is sent until the awaitable returned by all(), first() or one() is
// awaited. That awaitable may outlive this object, but not its owner.
template<mapped_entity Entity, typename Owner, typename Query>
class entity_select {
public:
    // Calling it again narrows the query: both predicates must hold.
    template<is_predicate Predicate>
    [[nodiscard]] auto where(Predicate &&predicate) && {
        return rebind(std::move(query_).where(std::forward<Predicate>(predicate)));
    }

    // Calling it again adds a column that orders the rows the earlier ones tie.
    template<typename T>
    [[nodiscard]] auto order_by(T Entity::*column, bool ascending = true) && {
        return rebind(std::move(query_).order_by(column, ascending));
    }

    template<typename T>
    [[nodiscard]] auto order_by(column_ref<Entity, T> column, bool ascending = true) && {
        return rebind(std::move(query_).order_by(column, ascending));
    }

    // col(...).asc() or col(...).desc()
    template<typename T>
    [[nodiscard]] auto order_by(detail::order_by_clause<Entity, T> clause) && {
        return rebind(std::move(query_).order_by(clause));
    }

    [[nodiscard]] auto limit(std::size_t count) && -> entity_select {
        return rebind(std::move(query_).limit(count));
    }

    [[nodiscard]] auto offset(std::size_t count) && -> entity_select {
        return rebind(std::move(query_).offset(count));
    }

    // Every matching row.
    [[nodiscard]] auto all() && -> pg_awaitable<std::vector<Entity>> {
        return detail::read_all<Entity>(run());
    }

    // The first matching row, if there is one. Without order_by(), which row
    // comes first is up to PostgreSQL.
    [[nodiscard]] auto first() && -> pg_awaitable<std::optional<Entity>> {
        read_at_most(1);
        return detail::read_first<Entity>(run());
    }

    // The only matching row: errc::not_found when there is none, and
    // errc::multiple_rows when there are several.
    [[nodiscard]] auto one() && -> pg_awaitable<Entity> {
        // A second row is enough to know that the match is not unique.
        read_at_most(2);
        return detail::read_one<Entity>(run());
    }

private:
    friend Owner;
    template<mapped_entity, typename, typename>
    friend class entity_select;

    entity_select(Owner &owner, Query query) : owner_{&owner}, query_{std::move(query)} {
    }

    template<typename NewQuery>
    [[nodiscard]] auto rebind(NewQuery query) const -> entity_select<Entity, Owner, NewQuery> {
        return {*owner_, std::move(query)};
    }

    void read_at_most(std::size_t count) {
        query_.limit_n = std::min(query_.limit_n.value_or(count), count);
    }

    [[nodiscard]] auto run() const -> pg_awaitable<pg::result> {
        return owner_->run(query_.to_command(make_schema<Entity>()));
    }

    Owner *owner_;
    Query query_;
};

} // namespace atlas
