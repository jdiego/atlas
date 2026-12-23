#pragma once

#include "atlas/async/async_connection.hpp"
#include "atlas/postgres/codec.hpp"
#include "atlas/postgres/sql_command.hpp"
#include "atlas/query/projection.hpp"
#include "atlas/query/select.hpp"
#include "atlas/query/view.hpp"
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

// How a query that selects Selected, a std::tuple of expressions, reads its rows.
template <typename Selected, typename LeftJoined>
struct expression_rows {
    using row_type = row_type_t<Selected, LeftJoined>;

    [[nodiscard]] static auto read(const pg::result &result, std::size_t row) -> std::expected<row_type, pg::error> {
        if constexpr (std::tuple_size_v<Selected> == 1) {
            return read_expression<std::tuple_element_t<0, Selected>, LeftJoined>(result, row, 0);
        } else {
            return read_expressions<LeftJoined>(result, row, std::type_identity<Selected>{},
                                                std::make_index_sequence<std::tuple_size_v<Selected>>{});
        }
    }
};

// How a query that selects a view reads its rows: the column of each field is
// its position in the binding.
template <typename View, typename LeftJoined>
struct view_rows {
    using row_type = View;

    [[nodiscard]] static auto read(const pg::result &result, std::size_t row) -> std::expected<View, pg::error> {
        View view{};
        std::optional<pg::error> failure;
        std::size_t next_column = 0;

        const auto read_field = [&]<typename Field>(const Field &field) {
            auto value =
                decode_cell<selected_type_t<typename Field::expression_type, LeftJoined>>(result, row, next_column++);
            if (!value) {
                failure = std::move(value.error());
                return false;
            }
            view.*field.member = std::move(*value);
            return true;
        };
        std::apply([&](const auto &...fields) { (void)(read_field(fields) && ...); }, view_of<View>().fields);

        if (failure) {
            return std::unexpected(std::move(*failure));
        }
        return view;
    }
};

// These take the pending result by value, so a terminal's awaitable owns its
// SQL and parameters and does not refer to the query that produced them. Rows is
// expression_rows or view_rows.

template <typename Rows>
[[nodiscard]] auto read_all(pg_awaitable<pg::result> pending) -> pg_awaitable<std::vector<typename Rows::row_type>> {
    auto result = co_await std::move(pending);
    if (!result) {
        co_return std::unexpected(result.error());
    }

    std::vector<typename Rows::row_type> values;
    values.reserve(result->rows());
    for (std::size_t row = 0; row < result->rows(); ++row) {
        auto value = Rows::read(*result, row);
        if (!value) {
            co_return std::unexpected(value.error());
        }
        values.push_back(std::move(*value));
    }
    co_return std::move(values);
}

template <typename Rows>
[[nodiscard]] auto read_first(pg_awaitable<pg::result> pending)
    -> pg_awaitable<std::optional<typename Rows::row_type>> {
    auto result = co_await std::move(pending);
    if (!result) {
        co_return std::unexpected(result.error());
    }
    if (result->rows() == 0) {
        co_return std::optional<typename Rows::row_type>{};
    }

    auto value = Rows::read(*result, 0);
    if (!value) {
        co_return std::unexpected(value.error());
    }
    co_return std::optional<typename Rows::row_type>{std::in_place, std::move(*value)};
}

template <typename Rows>
[[nodiscard]] auto read_one(pg_awaitable<pg::result> pending) -> pg_awaitable<typename Rows::row_type> {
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

    auto value = Rows::read(*result, 0);
    if (!value) {
        co_return std::unexpected(value.error());
    }
    co_return std::move(*value);
}

// Binds a query to its owner, with Source as the FROM source. Its rows are of type
// View or, when that is void, of the types of the selected expressions.
template <typename Source, from_origin Origin = from_origin::chosen, typename View = void, typename Owner,
          typename Query>
[[nodiscard]] auto select_from(Owner &owner, Query query);

// The schema a query over Sources is rendered against. An entity that is a source
// twice appears twice, and the first table is used for both.
template <typename... Sources>
[[nodiscard]] constexpr auto schema_of(std::type_identity<std::tuple<Sources...>>) {
    return make_schema<source_entity_t<Sources>...>();
}

} // namespace detail

// A query bound to the session or transaction that runs it. Entity is its FROM
// entity. Create one with select<Entity>(), select<E1, E2, ...>(), select<View>()
// or select(expressions...) on either.
//
// A row is what the query selects: a whole entity, the value of a single
// expression, a std::tuple of the values of several, or a View. A column or
// entity that a left join brought in is a std::optional, empty when the join
// found no row.
//
// Nothing is sent until the awaitable returned by all(), first() or one() is
// awaited. That awaitable may outlive this object, but not its owner.
template <mapped_entity Entity, typename Owner, typename Query, from_origin Origin = from_origin::chosen,
          typename View = void>
class entity_select {
    using Selected = decltype(Query::selected);
    using LeftJoined = typename Query::left_joined_sources;
    using Rows = std::conditional_t<std::is_void_v<View>, detail::expression_rows<Selected, LeftJoined>,
                                    detail::view_rows<View, LeftJoined>>;
    using Row = typename Rows::row_type;

public:
    // Reads from Source instead of the entity the selected expressions name,
    // which then has to be joined.
    template <mapped_source Source>
    [[nodiscard]] auto from() && {
        static_assert(Origin == from_origin::inferred, "from<>() must directly follow select(expressions...) or "
                                                       "select<View>(); select<E1, E2, ...>() reads from E1");
        return detail::select_from<Source, from_origin::chosen, View>(*owner_, std::move(query_));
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
        return detail::read_all<Rows>(run());
    }

    // The first matching row, if there is one. Without order_by(), which row
    // comes first is up to PostgreSQL.
    [[nodiscard]] auto first() && -> pg_awaitable<std::optional<Row>> {
        read_at_most(1);
        return detail::read_first<Rows>(run());
    }

    // The only matching row: errc::not_found when there is none, and
    // errc::multiple_rows when there are several.
    [[nodiscard]] auto one() && -> pg_awaitable<Row> {
        // A second row is enough to know that the match is not unique.
        read_at_most(2);
        return detail::read_one<Rows>(run());
    }

private:
    friend Owner;
    template <mapped_entity, typename, typename, from_origin, typename>
    friend class entity_select;
    template <typename Source, from_origin AnyOrigin, typename AnyView, typename AnyOwner, typename AnyQuery>
    friend auto detail::select_from(AnyOwner &owner, AnyQuery query);

    entity_select(Owner &owner, Query query) : owner_{&owner}, query_{std::move(query)} {
    }

    template <typename NewQuery>
    [[nodiscard]] auto rebind(NewQuery query) const
        -> entity_select<Entity, Owner, NewQuery, from_origin::chosen, View> {
        return {*owner_, std::move(query)};
    }

    void read_at_most(std::size_t count) {
        query_.limit_n = std::min(query_.limit_n.value_or(count), count);
    }

    [[nodiscard]] auto run() const -> pg_awaitable<pg::result> {
        static_assert(!detail::mixes_aggregates_v<Selected> || std::tuple_size_v<decltype(Query::group_cols)> != 0,
                      "a query without group_by() cannot select both an aggregate and a plain column or entity");
        if constexpr (!std::is_void_v<View>) {
            detail::check_field_types<View, LeftJoined>();
        }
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
template <typename Owner, typename Query, typename View = void>
class select_without_from {
public:
    template <mapped_source Source>
    [[nodiscard]] auto from() && {
        return detail::select_from<Source, from_origin::chosen, View>(*owner_, std::move(query_));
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

template <typename Source, from_origin Origin, typename View, typename Owner, typename Query>
auto select_from(Owner &owner, Query query) {
    auto from_source = std::move(query).template from<Source>();
    return entity_select<source_entity_t<Source>, Owner, decltype(from_source), Origin, View>{owner,
                                                                                              std::move(from_source)};
}

// Starts the query of select<First, Rest...>(), which reads from First.
template <typename First, typename... Rest, typename Owner>
[[nodiscard]] auto start_entity_select(Owner &owner) {
    static_assert(!mapped_view<First> && (!mapped_view<Rest> && ...),
                  "a type cannot be both a mapped entity and a view");
    static_assert(!has_repeated_source<std::tuple<canonical_source_t<First>, canonical_source_t<Rest>...>>,
                  "select<E1, E2, ...>() names the same entity twice: tell its instances apart with table_instance");
    return select_from<First>(owner, atlas::select(atlas::all<First>(), atlas::all<Rest>()...));
}

// Binds a query to its owner, with the FROM source already set when the selected
// expressions name exactly one. from<>() can still replace it.
template <typename View = void, typename Owner, typename Query>
[[nodiscard]] auto infer_from(Owner &owner, Query query) {
    using Source = sole_source_t<decltype(query.selected)>;
    if constexpr (std::is_void_v<Source>) {
        return select_without_from<Owner, Query, View>{owner, std::move(query)};
    } else {
        return select_from<Source, from_origin::inferred, View>(owner, std::move(query));
    }
}

// Starts the query of select(expressions...).
template <typename Owner, typename... Expressions>
[[nodiscard]] auto start_select(Owner &owner, Expressions &&...expressions) {
    return infer_from(owner, atlas::select(std::forward<Expressions>(expressions)...));
}

// Starts the query of select<View>().
template <typename View, typename Owner>
[[nodiscard]] auto start_view_select(Owner &owner) {
    return infer_from<std::remove_cvref_t<View>>(owner, select_view<View>());
}

} // namespace detail

} // namespace atlas
