#pragma once

#include "atlas/async/async_connection.hpp"
#include "atlas/postgres/codec.hpp"
#include "atlas/postgres/sql_command.hpp"
#include "atlas/query/projection.hpp"
#include "atlas/query/select.hpp"
#include "atlas/runtime/statement_reuse.hpp"
#include "atlas/schema/mapping.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace atlas {

// Whether a query's FROM entity was chosen by the caller, or found in the
// expressions it selects and still open to .from<>().
enum class from_origin : std::uint8_t { chosen, inferred };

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

// How many columns of the result an expression takes.
template <typename Expression>
[[nodiscard]] consteval auto column_width() -> std::size_t {
    if constexpr (is_all_columns_v<Expression>) {
        return decltype(mapping_of<typename Expression::entity_type>())::column_count;
    } else {
        return 1;
    }
}

// Decodes the value of one expression, whose columns start at first_column.
// LeftJoined holds the sources that a left join brought in.
template <typename Expression, typename LeftJoined>
[[nodiscard]] auto read_expression(const pg::result &result, std::size_t row, std::size_t first_column)
    -> std::expected<selected_type_t<Expression, LeftJoined>, pg::error> {
    if constexpr (!is_all_columns_v<Expression>) {
        return decode_cell<selected_type_t<Expression, LeftJoined>>(result, row, first_column);
    } else if constexpr (may_be_missing<Expression, LeftJoined>) {
        return decode_optional_row(result, row, mapping_of<typename Expression::entity_type>(), first_column);
    } else {
        return decode_row(result, row, mapping_of<typename Expression::entity_type>(), first_column);
    }
}

// Decodes the values of a row by position: the order of the SELECT list.
template <typename LeftJoined, typename... Expressions, std::size_t... Positions>
[[nodiscard]] auto read_expressions(const pg::result &result, std::size_t row,
                                    std::type_identity<std::tuple<Expressions...>>, std::index_sequence<Positions...>)
    -> std::expected<std::tuple<selected_type_t<Expressions, LeftJoined>...>, pg::error> {
    // Braces evaluate their elements in order, so each expression starts where
    // the one before it ends.
    std::size_t next_column = 0;
    const std::array<std::size_t, sizeof...(Expressions)> first_columns{
        std::exchange(next_column, next_column + column_width<Expressions>())...};
    std::tuple<std::expected<selected_type_t<Expressions, LeftJoined>, pg::error>...> values{
        read_expression<Expressions, LeftJoined>(result, row, first_columns[Positions])...};

    std::optional<pg::error> failure;
    const auto keep_first_failure = [&failure](const auto &value) {
        if (!value && !failure) {
            failure = value.error();
        }
    };
    (keep_first_failure(std::get<Positions>(values)), ...);
    if (failure) {
        return std::unexpected(std::move(*failure));
    }
    return std::tuple<selected_type_t<Expressions, LeftJoined>...>{std::move(*std::get<Positions>(values))...};
}

// Reads a row of a query that selects Selected, a std::tuple of expressions.
template <typename Selected, typename LeftJoined>
[[nodiscard]] auto read_row(const pg::result &result, std::size_t row)
    -> std::expected<row_type_t<Selected, LeftJoined>, pg::error> {
    if constexpr (std::tuple_size_v<Selected> == 1) {
        return read_expression<std::tuple_element_t<0, Selected>, LeftJoined>(result, row, 0);
    } else {
        return read_expressions<LeftJoined>(result, row, std::type_identity<Selected>{},
                                            std::make_index_sequence<std::tuple_size_v<Selected>>{});
    }
}

// These take the pending result by value, so a terminal's awaitable owns its
// SQL and parameters and does not refer to the query that produced them.

template <typename Selected, typename LeftJoined>
[[nodiscard]] auto read_all(pg_awaitable<pg::result> pending)
    -> pg_awaitable<std::vector<row_type_t<Selected, LeftJoined>>> {
    auto result = co_await std::move(pending);
    if (!result) {
        co_return std::unexpected(result.error());
    }

    std::vector<row_type_t<Selected, LeftJoined>> values;
    values.reserve(result->rows());
    for (std::size_t row = 0; row < result->rows(); ++row) {
        auto value = read_row<Selected, LeftJoined>(*result, row);
        if (!value) {
            co_return std::unexpected(value.error());
        }
        values.push_back(std::move(*value));
    }
    co_return std::move(values);
}

template <typename Selected, typename LeftJoined>
[[nodiscard]] auto read_first(pg_awaitable<pg::result> pending)
    -> pg_awaitable<std::optional<row_type_t<Selected, LeftJoined>>> {
    auto result = co_await std::move(pending);
    if (!result) {
        co_return std::unexpected(result.error());
    }
    if (result->rows() == 0) {
        co_return std::optional<row_type_t<Selected, LeftJoined>>{};
    }

    auto value = read_row<Selected, LeftJoined>(*result, 0);
    if (!value) {
        co_return std::unexpected(value.error());
    }
    co_return std::optional<row_type_t<Selected, LeftJoined>>{std::in_place, std::move(*value)};
}

template <typename Selected, typename LeftJoined>
[[nodiscard]] auto read_one(pg_awaitable<pg::result> pending) -> pg_awaitable<row_type_t<Selected, LeftJoined>> {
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

    auto value = read_row<Selected, LeftJoined>(*result, 0);
    if (!value) {
        co_return std::unexpected(value.error());
    }
    co_return std::move(*value);
}

// Binds a query to its owner, with Source as the FROM source.
template <typename Source, from_origin Origin = from_origin::chosen, typename Owner, typename Query>
[[nodiscard]] auto select_from(Owner &owner, Query query);

// The schema a query over Sources is rendered against. An entity that is a source
// twice appears twice, and the first table is used for both.
template <typename... Sources>
[[nodiscard]] constexpr auto schema_of(std::type_identity<std::tuple<Sources...>>) {
    return make_schema<source_entity_t<Sources>...>();
}

} // namespace detail

// A query bound to the session or transaction that runs it. Entity is its FROM
// entity. Create one with select<Entity>(), select<E1, E2, ...>() or
// select(expressions...) on either.
//
// A row is what the query selects: a whole entity, the value of a single
// expression, or a std::tuple of the values of several. A column or entity that
// a left join brought in is a std::optional, empty when the join found no row.
//
// Nothing is sent until the awaitable returned by all(), first() or one() is
// awaited. That awaitable may outlive this object, but not its owner.
template <mapped_entity Entity, typename Owner, typename Query, from_origin Origin = from_origin::chosen>
class entity_select {
    using Selected = decltype(Query::selected);
    using LeftJoined = typename Query::left_joined_sources;
    using Row = detail::row_type_t<Selected, LeftJoined>;

public:
    // Reads from Source instead of the entity the selected expressions name,
    // which then has to be joined.
    template <mapped_source Source>
    [[nodiscard]] auto from() && {
        static_assert(Origin == from_origin::inferred,
                      "from<>() must directly follow select(expressions...); select<E1, E2, ...>() reads from E1");
        return detail::select_from<Source>(*owner_, std::move(query_));
    }

    // Keeps the pairs of rows that satisfy the predicate. It may name the FROM
    // entity, the sources joined before, and Source.
    template <mapped_source Source, is_predicate Predicate>
    [[nodiscard]] auto inner_join(Predicate &&on) && {
        return rebind(std::move(query_).template inner_join<Source>(std::forward<Predicate>(on)));
    }

    // As inner_join, and also keeps the rows that match no row of Source.
    template <mapped_source Source, is_predicate Predicate>
    [[nodiscard]] auto left_join(Predicate &&on) && {
        return rebind(std::move(query_).template left_join<Source>(std::forward<Predicate>(on)));
    }

    // Calling it again narrows the query: both predicates must hold.
    template<is_predicate Predicate>
    [[nodiscard]] auto where(Predicate &&predicate) && {
        return rebind(std::move(query_).where(std::forward<Predicate>(predicate)));
    }

    // Calling it again adds a column that orders the rows the earlier ones tie.
    template <typename Ordered, typename T>
    [[nodiscard]] auto order_by(T Ordered::*column, bool ascending = true) && {
        return rebind(std::move(query_).order_by(column, ascending));
    }

    template <typename Ordered, typename T, typename Tag>
    [[nodiscard]] auto order_by(column_ref<Ordered, T, Tag> column, bool ascending = true) && {
        return rebind(std::move(query_).order_by(column, ascending));
    }

    // col(...).asc() or col(...).desc()
    template <typename Ordered, typename T, typename Tag>
    [[nodiscard]] auto order_by(detail::order_by_clause<Ordered, T, Tag> clause) && {
        return rebind(std::move(query_).order_by(clause));
    }

    template <is_aggregate Aggregate>
    [[nodiscard]] auto order_by(Aggregate aggregate, bool ascending = true) && {
        return rebind(std::move(query_).order_by(aggregate, ascending));
    }

    // count(...).asc() or count(...).desc(), or those of another aggregate.
    template <typename Aggregate>
    [[nodiscard]] auto order_by(detail::aggregate_order<Aggregate> clause) && {
        return rebind(std::move(query_).order_by(clause));
    }

    // Returns a row per distinct combination of the columns. Calling it again adds
    // columns. PostgreSQL decides which other columns may be selected, and rejects
    // the rest with errc::grouping_error.
    template <typename... Columns>
    [[nodiscard]] auto group_by(Columns... columns) && {
        return rebind(std::move(query_).group_by(columns...));
    }

    // Keeps the groups that satisfy the predicate, which may compare aggregates.
    // Needs group_by() before it. Calling it again narrows the query.
    template <is_predicate Predicate>
    [[nodiscard]] auto having(Predicate &&predicate) && {
        return rebind(std::move(query_).having(std::forward<Predicate>(predicate)));
    }

    [[nodiscard]] auto limit(std::size_t count) && {
        return rebind(std::move(query_).limit(count));
    }

    [[nodiscard]] auto offset(std::size_t count) && {
        return rebind(std::move(query_).offset(count));
    }

    // Every matching row.
    [[nodiscard]] auto all() && -> pg_awaitable<std::vector<Row>> {
        return detail::read_all<Selected, LeftJoined>(run());
    }

    // The first matching row, if there is one. Without order_by(), which row
    // comes first is up to PostgreSQL.
    [[nodiscard]] auto first() && -> pg_awaitable<std::optional<Row>> {
        read_at_most(1);
        return detail::read_first<Selected, LeftJoined>(run());
    }

    // The only matching row: errc::not_found when there is none, and
    // errc::multiple_rows when there are several.
    [[nodiscard]] auto one() && -> pg_awaitable<Row> {
        // A second row is enough to know that the match is not unique.
        read_at_most(2);
        return detail::read_one<Selected, LeftJoined>(run());
    }

private:
    friend Owner;
    template <mapped_entity, typename, typename, from_origin>
    friend class entity_select;
    template <typename Source, from_origin AnyOrigin, typename AnyOwner, typename AnyQuery>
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
        static_assert(!detail::mixes_aggregates_v<Selected> || std::tuple_size_v<decltype(Query::group_cols)> != 0,
                      "a query without group_by() cannot select both an aggregate and a plain column or entity");
        const auto reuse = detail::returns_compared_columns(query_) ? detail::statement_reuse::cached
                                                                    : detail::statement_reuse::never;
        return owner_->run(query_.to_command(detail::schema_of(std::type_identity<typename Query::sources>{})), reuse);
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
    template <mapped_source Source>
    [[nodiscard]] auto from() && {
        return detail::select_from<Source>(*owner_, std::move(query_));
    }

    template <typename Source, typename... Args>
    void inner_join(Args &&...) && {
        require_from<Source, Args...>();
    }
    template <typename Source, typename... Args>
    void left_join(Args &&...) && {
        require_from<Source, Args...>();
    }
    template<typename... Args>
    void where(Args &&...) && {
        require_from<Args...>();
    }
    template<typename... Args>
    void order_by(Args &&...) && {
        require_from<Args...>();
    }
    template <typename... Args>
    void group_by(Args &&...) && {
        require_from<Args...>();
    }
    template <typename... Args>
    void having(Args &&...) && {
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

template <typename Source, from_origin Origin, typename Owner, typename Query>
auto select_from(Owner &owner, Query query) {
    auto from_source = std::move(query).template from<Source>();
    return entity_select<source_entity_t<Source>, Owner, decltype(from_source), Origin>{owner, std::move(from_source)};
}

// Starts the query of select<First, Rest...>(), which reads from First.
template <typename First, typename... Rest, typename Owner>
[[nodiscard]] auto start_entity_select(Owner &owner) {
    static_assert(!has_repeated_source<std::tuple<canonical_source_t<First>, canonical_source_t<Rest>...>>,
                  "select<E1, E2, ...>() names the same entity twice: tell its instances apart with table_instance");
    return select_from<First>(owner, atlas::select(atlas::all<First>(), atlas::all<Rest>()...));
}

// Starts the query of select(expressions...), with the FROM source already set
// when the expressions name exactly one. from<>() can still replace it.
template<typename Owner, typename... Expressions>
[[nodiscard]] auto start_select(Owner &owner, Expressions &&...expressions) {
    auto query = atlas::select(std::forward<Expressions>(expressions)...);
    using Source = sole_source_t<decltype(query.selected)>;
    if constexpr (std::is_void_v<Source>) {
        return select_without_from<Owner, decltype(query)>{owner, std::move(query)};
    } else {
        return select_from<Source, from_origin::inferred>(owner, std::move(query));
    }
}

} // namespace detail

} // namespace atlas
