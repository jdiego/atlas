#pragma once

#include "atlas/async/async_connection.hpp"
#include "atlas/postgres/codec.hpp"
#include "atlas/postgres/sql_command.hpp"
#include "atlas/query/projection.hpp"
#include "atlas/query/select.hpp"
#include "atlas/runtime/statement_reuse.hpp"
#include "atlas/schema/mapping.hpp"

#include <algorithm>
#include <cstddef>
#include <expected>
#include <optional>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace atlas {

namespace detail {

template<typename T>
[[nodiscard]] auto decode_cell(const pg::result &result, std::size_t row, std::size_t column)
    -> std::expected<T, pg::error> {
    static_assert(postgres_result<T>, "selected expression type has no PostgreSQL result codec");
    auto cell = result_cell(result, row, column);
    if (!cell) {
        return std::unexpected(cell.error());
    }
    return decode_value<T>(*cell);
}

// Decodes the columns of a row by position: the order of the SELECT list.
template<typename... Ts, std::size_t... Columns>
[[nodiscard]] auto decode_tuple(const pg::result &result, std::size_t row, std::type_identity<std::tuple<Ts...>>,
                                std::index_sequence<Columns...>) -> std::expected<std::tuple<Ts...>, pg::error> {
    std::tuple<std::expected<Ts, pg::error>...> cells{decode_cell<Ts>(result, row, Columns)...};

    std::optional<pg::error> failure;
    const auto keep_first_failure = [&failure](const auto &cell) {
        if (!cell && !failure) {
            failure = cell.error();
        }
    };
    (keep_first_failure(std::get<Columns>(cells)), ...);
    if (failure) {
        return std::unexpected(std::move(*failure));
    }
    return std::tuple<Ts...>{std::move(*std::get<Columns>(cells))...};
}

// Reads a row of a query that selects Selected, a std::tuple of expressions.
template<typename Selected>
[[nodiscard]] auto read_row(const pg::result &result, std::size_t row)
    -> std::expected<row_type_t<Selected>, pg::error> {
    using Row = row_type_t<Selected>;
    if constexpr (is_all_columns_v<std::tuple_element_t<0, Selected>>) {
        return decode_row<Row>(result, row, mapping_of<Row>());
    } else if constexpr (std::tuple_size_v<Selected> == 1) {
        return decode_cell<Row>(result, row, 0);
    } else {
        return decode_tuple(result, row, std::type_identity<Row>{},
                            std::make_index_sequence<std::tuple_size_v<Selected>>{});
    }
}

// These take the pending result by value, so a terminal's awaitable owns its
// SQL and parameters and does not refer to the query that produced them.

template<typename Selected>
[[nodiscard]] auto read_all(pg_awaitable<pg::result> pending) -> pg_awaitable<std::vector<row_type_t<Selected>>> {
    auto result = co_await std::move(pending);
    if (!result) {
        co_return std::unexpected(result.error());
    }

    std::vector<row_type_t<Selected>> values;
    values.reserve(result->rows());
    for (std::size_t row = 0; row < result->rows(); ++row) {
        auto value = read_row<Selected>(*result, row);
        if (!value) {
            co_return std::unexpected(value.error());
        }
        values.push_back(std::move(*value));
    }
    co_return std::move(values);
}

template<typename Selected>
[[nodiscard]] auto read_first(pg_awaitable<pg::result> pending) -> pg_awaitable<std::optional<row_type_t<Selected>>> {
    auto result = co_await std::move(pending);
    if (!result) {
        co_return std::unexpected(result.error());
    }
    if (result->rows() == 0) {
        co_return std::optional<row_type_t<Selected>>{};
    }

    auto value = read_row<Selected>(*result, 0);
    if (!value) {
        co_return std::unexpected(value.error());
    }
    co_return std::optional<row_type_t<Selected>>{std::move(*value)};
}

template<typename Selected>
[[nodiscard]] auto read_one(pg_awaitable<pg::result> pending) -> pg_awaitable<row_type_t<Selected>> {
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

    auto value = read_row<Selected>(*result, 0);
    if (!value) {
        co_return std::unexpected(value.error());
    }
    co_return std::move(*value);
}

// Binds a query to its owner, with Source as the FROM source.
template<typename Source, typename Owner, typename Query>
[[nodiscard]] auto select_from(Owner &owner, Query query);

} // namespace detail

// A query over one entity, bound to the session or transaction that runs it.
// Create one with select<Entity>() or select(expressions...) on either.
//
// A row is what the query selects: a whole Entity, the value of a single
// expression, or a std::tuple of the values of several.
//
// Nothing is sent until the awaitable returned by all(), first() or one() is
// awaited. That awaitable may outlive this object, but not its owner.
template<mapped_entity Entity, typename Owner, typename Query>
class entity_select {
    using Selected = decltype(Query::selected);
    using Row = detail::row_type_t<Selected>;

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
    [[nodiscard]] auto all() && -> pg_awaitable<std::vector<Row>> {
        return detail::read_all<Selected>(run());
    }

    // The first matching row, if there is one. Without order_by(), which row
    // comes first is up to PostgreSQL.
    [[nodiscard]] auto first() && -> pg_awaitable<std::optional<Row>> {
        read_at_most(1);
        return detail::read_first<Selected>(run());
    }

    // The only matching row: errc::not_found when there is none, and
    // errc::multiple_rows when there are several.
    [[nodiscard]] auto one() && -> pg_awaitable<Row> {
        // A second row is enough to know that the match is not unique.
        read_at_most(2);
        return detail::read_one<Selected>(run());
    }

private:
    friend Owner;
    template<mapped_entity, typename, typename>
    friend class entity_select;
    template<typename Source, typename AnyOwner, typename AnyQuery>
    friend auto detail::select_from(AnyOwner &owner, AnyQuery query);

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
        static_assert(!detail::mixes_aggregates_v<Selected>,
                      "a query without grouping cannot select both an aggregate and a plain column");
        const auto reuse = detail::returns_compared_columns(query_) ? detail::statement_reuse::cached
                                                                    : detail::statement_reuse::never;
        return owner_->run(query_.to_command(make_schema<Entity>()), reuse);
    }

    Owner *owner_;
    Query query_;
};

// A query whose expressions do not name exactly one entity: count() names none,
// and columns of two entities name both. from() chooses the table to read;
// nothing else compiles before it.
template<typename Owner, typename Query>
class select_without_from {
public:
    template<typename Source>
    [[nodiscard]] auto from() && {
        return detail::select_from<Source>(*owner_, std::move(query_));
    }

    template<typename... Args>
    void where(Args &&...) && {
        require_from<Args...>();
    }
    template<typename... Args>
    void order_by(Args &&...) && {
        require_from<Args...>();
    }
    template<typename... Args>
    void limit(Args &&...) && {
        require_from<Args...>();
    }
    template<typename... Args>
    void offset(Args &&...) && {
        require_from<Args...>();
    }
    template<typename... Args>
    void all(Args &&...) && {
        require_from<Args...>();
    }
    template<typename... Args>
    void first(Args &&...) && {
        require_from<Args...>();
    }
    template<typename... Args>
    void one(Args &&...) && {
        require_from<Args...>();
    }

    select_without_from(Owner &owner, Query query) : owner_{&owner}, query_{std::move(query)} {
    }

private:
    template<typename... Args>
    static consteval void require_from() {
        static_assert(detail::always_false<std::tuple<Args...>>,
                      "this query does not name exactly one entity: name the FROM entity with .from<Entity>()");
    }

    Owner *owner_;
    Query query_;
};

namespace detail {

template<typename Source, typename Owner, typename Query>
auto select_from(Owner &owner, Query query) {
    auto from_source = std::move(query).template from<Source>();
    return entity_select<source_entity_t<Source>, Owner, decltype(from_source)>{owner, std::move(from_source)};
}

// Starts the query of select(expressions...), with the FROM source already set
// when the expressions name exactly one.
template<typename Owner, typename... Expressions>
[[nodiscard]] auto start_select(Owner &owner, Expressions &&...expressions) {
    auto query = atlas::select(std::forward<Expressions>(expressions)...);
    using Source = sole_source_t<decltype(query.selected)>;
    if constexpr (std::is_void_v<Source>) {
        return select_without_from<Owner, decltype(query)>{owner, std::move(query)};
    } else {
        return select_from<Source>(owner, std::move(query));
    }
}

} // namespace detail

} // namespace atlas
