#pragma once
//
// SELECT query builder using compile-time method chaining.
//
// select_query_impl is the internal type that accumulates all query state as
// template parameters.  select_query<ColRefs...> is the user-facing alias
// for the initial (no FROM, joins or other clauses) state.
//
// Method chaining pattern:
//   Each builder method takes *this by rvalue reference (&&) and returns a
//   new select_query_impl specialisation with an updated type parameter
//   (e.g. a different WherePred).  The old object is consumed and must not
//   be used after the call.
//
// Serialisation:
//   to_command(db) walks the query state once, at runtime, and returns the SQL
//   with its parameters, or the reason it could not be rendered. It requires
//   the storage_t to resolve table aliases and column names. to_sql(db) and
//   params(db) return one half of it.

#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>

#include "atlas/detail/type_utils.hpp"
#include "atlas/query/aggregate.hpp"
#include "atlas/query/expr.hpp"
#include "atlas/query/join.hpp"
#include "atlas/query/predicate.hpp"
#include "atlas/query/source.hpp"
#include "atlas/query/sources.hpp"
#include "atlas/query/sql_serialize.hpp"
#include "atlas/schema/storage.hpp"

namespace atlas {

namespace detail {

template <typename Tag, typename Entity, typename T>
constexpr auto tagged_column_ref(T Entity::*ptr) -> atlas::column_ref<Entity, T, Tag> {
    return {ptr};
}

} // namespace detail

// ---------------------------------------------------------------------------
// all_columns marker
// ---------------------------------------------------------------------------

template <typename Source>
struct all_columns_t {
    using source_type = detail::canonical_source_t<Source>;
    using entity_type = detail::source_entity_t<source_type>;
    using tag_type = detail::source_tag_t<source_type>;
};

template <typename T>
struct is_all_columns : std::false_type {};

template <typename Source>
struct is_all_columns<all_columns_t<Source>> : std::true_type {};

template <typename T>
inline constexpr bool is_all_columns_v = is_all_columns<T>::value;

// ---------------------------------------------------------------------------
// Internal: normalise select() and group_by() arguments
// ---------------------------------------------------------------------------

namespace detail {

// Member pointer → column_ref (wrap).
template <typename Entity, typename T>
constexpr auto normalize_select_col(T Entity::*ptr) -> atlas::column_ref<Entity, T> {
    return atlas::column_ref<Entity, T>{ptr};
}

// Already-wrapped type (aggregate node, column_ref): pass through.
template <typename T>
    requires(!std::is_member_pointer_v<std::remove_cvref_t<T>>)
constexpr auto normalize_select_col(T &&t) -> std::remove_cvref_t<T> {
    return std::forward<T>(t);
}

} // namespace detail

// ---------------------------------------------------------------------------
// select_query_impl — full template state
// ---------------------------------------------------------------------------

template <typename Selected,                    // std::tuple<column_ref<...>|agg, ...>
          typename FromEntity = std::monostate, // entity type supplied by .from<E>()
          typename WherePred = std::monostate,  // predicate node or std::monostate
          typename OrderBy = std::tuple<>,      // std::tuple<order_by_clause<...>, ...>
          typename Joins = std::tuple<>,        // std::tuple<join_clause<...>, ...>
          typename FromTag = void,              // tag for self-join on FROM entity
          typename GroupBy = std::tuple<>,      // std::tuple<column_ref<...>, ...>
          typename HavingPred = std::monostate  // predicate node or std::monostate
          >
struct select_query_impl {

    using from_source = detail::source_from_parts_t<FromEntity, FromTag>;

    // Every source the query may name, and those whose row may be missing.
    using sources = detail::query_sources_t<from_source, Joins>;
    using left_joined_sources = detail::left_joined_sources_t<Joins>;

    // Runtime state — stored by value.
    Selected selected;
    WherePred where_pred;
    OrderBy order_cols;
    Joins joins;
    GroupBy group_cols;
    HavingPred having_pred;
    std::optional<std::size_t> limit_n;
    std::optional<std::size_t> offset_n;

    // Named state transitions keep public method signatures in query terms
    // rather than exposing tuple plumbing from detail::.
    using self_t = select_query_impl<Selected, FromEntity, WherePred, OrderBy, Joins, FromTag, GroupBy, HavingPred>;

    template <typename NewFromEntity = FromEntity, typename NewWherePred = WherePred, typename NewOrderBy = OrderBy,
              typename NewJoins = Joins, typename NewFromTag = FromTag, typename NewGroupBy = GroupBy,
              typename NewHavingPred = HavingPred>
    using rebind_t = select_query_impl<Selected, NewFromEntity, NewWherePred, NewOrderBy, NewJoins, NewFromTag,
                                       NewGroupBy, NewHavingPred>;

    template <typename Source, typename Tag = void>
    using with_from_t = rebind_t<detail::source_entity_t<detail::qualify_source_t<Source, Tag>>, WherePred, OrderBy,
                                 Joins, detail::source_tag_t<detail::qualify_source_t<Source, Tag>>>;

    template <typename Predicate>
    using with_where_t = rebind_t<FromEntity, detail::combined_predicate_t<WherePred, Predicate>, OrderBy, Joins, FromTag>;

    template <typename Clause>
    using with_order_t = rebind_t<FromEntity, WherePred, detail::tuple_append_t<OrderBy, Clause>, Joins, FromTag>;

    template <typename Entity, typename T, typename Tag = void>
    using with_order_by_t = with_order_t<detail::order_by_clause<Entity, T, Tag>>;

    template <typename... Columns>
    using with_group_by_t =
        rebind_t<FromEntity, WherePred, OrderBy, Joins, FromTag,
                 decltype(std::tuple_cat(std::declval<GroupBy>(), std::declval<std::tuple<Columns...>>()))>;

    template <typename Predicate>
    using with_having_t = rebind_t<FromEntity, WherePred, OrderBy, Joins, FromTag, GroupBy,
                                   detail::combined_predicate_t<HavingPred, Predicate>>;

    template <typename JoinClause>
    using with_join_clause_t =
        rebind_t<FromEntity, WherePred, OrderBy, detail::tuple_append_t<Joins, JoinClause>, FromTag>;

    template <typename RhsSource, typename OnPredicate, join_kind Kind, typename RhsTag = void>
    using with_join_t = with_join_clause_t<
        join_clause<detail::qualify_source_t<RhsSource, RhsTag>, std::remove_cvref_t<OnPredicate>, Kind>>;

    template <typename RhsSource, typename OnPredicate, typename RhsTag = void>
    using inner_join_result_t = with_join_t<RhsSource, OnPredicate, join_kind::inner, RhsTag>;

    template <typename RhsSource, typename OnPredicate, typename RhsTag = void>
    using left_join_result_t = with_join_t<RhsSource, OnPredicate, join_kind::left, RhsTag>;

    // -----------------------------------------------------------------------
    // .from<Source>()
    // -----------------------------------------------------------------------
    // Stamps the FROM entity type.  Typically called immediately after
    // select() when the entity cannot be deduced from the column list alone
    // (e.g. COUNT(*), or multi-entity column lists).
    template <typename Source, typename Tag = void>
    auto from() && -> with_from_t<Source, Tag> {
        /*
         * What this function does:
         *   Transfers all accumulated state into a new select_query_impl that
         *   fixes the FromEntity type to Entity.
         *
         * Key types involved:
         *   - select_query_impl<..., Entity, ...>: the returned type with
         *     FromEntity fixed.
         *
         * Preconditions:
         *   - from() should only be called once per query chain.
         *   - Entity must be registered in the storage_t passed to to_sql().
         *
         * Postconditions:
         *   - The returned query's FromEntity template parameter is Entity.
         *
         * Pitfalls:
         *   - Move, do not copy, all member fields to avoid expensive copies
         *     of large tuple/optional states.
         *
         * Source forms accepted:
         *   - .from<Entity>()                      (Tag=void; default alias)
         *   - .from<Entity, Tag>()                 (legacy two-arg form)
         *   - .from<table_instance<Entity, Tag>>() (preferred when tagged)
         *   The two-arg form and the table_instance form produce the same
         *   internal type. Mixing both — e.g. .from<table_instance<E,T1>, T2>()
         *   — is rejected at compile time by detail::qualify_source.
         *
         */
        return {std::move(selected),
                std::move(where_pred),
                std::move(order_cols),
                std::move(joins),
                std::move(group_cols),
                std::move(having_pred),
                limit_n,
                offset_n};
    }

    // -----------------------------------------------------------------------
    // .where(predicate)
    // -----------------------------------------------------------------------
    template <typename Predicate>
        requires is_predicate<Predicate>
    auto where(Predicate &&pred) && -> with_where_t<Predicate> {
        /*
         * What this function does:
         *   Attaches a WHERE predicate to the query. Calling it again narrows
         *   the query: both predicates must hold.
         *
         */
        static_assert(!detail::names_aggregate<Predicate>(), "an aggregate cannot be used in where()");
        return {std::move(selected),
                detail::combine_predicates(std::move(where_pred), std::forward<Predicate>(pred)),
                std::move(order_cols),
                std::move(joins),
                std::move(group_cols),
                std::move(having_pred),
                limit_n,
                offset_n};
    }

    // -----------------------------------------------------------------------
    // .order_by(member_ptr, ascending = true)
    // -----------------------------------------------------------------------
    template <typename Entity, typename T>
    auto order_by(T Entity::*col, bool ascending = true) && -> with_order_by_t<Entity, T> {
        /*
         *
         * What this function does:
         *   Appends an ORDER BY clause.  Multiple calls chain additional
         *   columns; they are serialised in call order.
         *
         * Key types involved:
         *   - detail::order_by_clause<Entity, T>: pairs the member pointer
         *     with the ascending flag.
         *   - with_order_by_t<Entity, T>: the returned query state.
         *
         * Preconditions:
         *   - col must be a valid member pointer registered in a table_t for Entity.
         *
         * Postconditions:
         *   - The returned query has one more element in its OrderBy.
         *
         */
        return std::move(*this).append_order(detail::order_by_clause<Entity, T>{col, ascending});
    }

    // For tagged self-join columns, pass a column_ref produced by
    // col<table_instance<E,Tag>>(...) to the column_ref overload below.
    template <typename Entity, typename T, typename Tag>
    auto order_by(column_ref<Entity, T, Tag> col, bool ascending = true) && -> with_order_by_t<Entity, T, Tag> {
        return std::move(*this).append_order(detail::order_by_clause<Entity, T, Tag>{col.ptr, ascending});
    }

    // As above, for col(...).asc() and col(...).desc().
    template <typename Entity, typename T, typename Tag>
    auto order_by(detail::order_by_clause<Entity, T, Tag> clause) && -> with_order_by_t<Entity, T, Tag> {
        return std::move(*this).append_order(clause);
    }

    // count(...), or another aggregate, which PostgreSQL computes for each group.
    template <is_aggregate Aggregate>
    auto order_by(Aggregate aggregate, bool ascending = true) && -> with_order_t<detail::aggregate_order<Aggregate>> {
        return std::move(*this).append_order(detail::aggregate_order<Aggregate>{aggregate, ascending});
    }

    // As above, for count(...).asc() and count(...).desc().
    template <typename Aggregate>
    auto order_by(detail::aggregate_order<Aggregate> clause) && -> with_order_t<detail::aggregate_order<Aggregate>> {
        return std::move(*this).append_order(clause);
    }

    // -----------------------------------------------------------------------
    // .group_by(columns...)
    // -----------------------------------------------------------------------
    // Returns a row per distinct combination of the columns, each a member
    // pointer or a col(...). Calling it again adds columns. PostgreSQL decides
    // which other columns the query may still select, and rejects the rest with
    // errc::grouping_error.
    template <typename... Columns>
    [[nodiscard]] auto group_by(Columns... columns) && {
        constexpr bool are_columns =
            sizeof...(Columns) > 0 && ((is_column_ref<Columns> || std::is_member_object_pointer_v<Columns>) && ...);
        static_assert(are_columns, "group_by() takes columns: member pointers or col(...)");
        if constexpr (are_columns) {
            using Result = with_group_by_t<decltype(detail::normalize_select_col(columns))...>;
            return Result{std::move(selected),
                          std::move(where_pred),
                          std::move(order_cols),
                          std::move(joins),
                          std::tuple_cat(std::move(group_cols), std::tuple{detail::normalize_select_col(columns)...}),
                          std::move(having_pred),
                          limit_n,
                          offset_n};
        } else {
            return std::move(*this);
        }
    }

    // -----------------------------------------------------------------------
    // .having(predicate)
    // -----------------------------------------------------------------------
    // Keeps the groups that satisfy the predicate, which may compare aggregates.
    // Calling it again narrows the query: both predicates must hold.
    template <is_predicate Predicate>
    [[nodiscard]] auto having(Predicate &&pred) && -> with_having_t<Predicate> {
        static_assert(std::tuple_size_v<GroupBy> > 0, "having() needs .group_by(...) before it");
        return {std::move(selected),
                std::move(where_pred),
                std::move(order_cols),
                std::move(joins),
                std::move(group_cols),
                detail::combine_predicates(std::move(having_pred), std::forward<Predicate>(pred)),
                limit_n,
                offset_n};
    }

    // -----------------------------------------------------------------------
    // .limit(n)
    // -----------------------------------------------------------------------
    auto limit(std::size_t n) && -> self_t {
        /*
         * What this function does:
         *   Sets the LIMIT clause.  The return type is the same specialisation
         *   so the limit can be chained freely before or after other methods.
         *
         * Preconditions:
         *   - n > 0 is not enforced at compile time; the developer may add a
         *     runtime assertion.
         *
         */
        limit_n = n;
        return std::move(*this);
    }

    // -----------------------------------------------------------------------
    // .offset(n)
    // -----------------------------------------------------------------------
    auto offset(std::size_t n) && -> self_t {
        /*
         * What this function does:
         *   Sets the OFFSET clause.
         *
         */
        offset_n = n;
        return std::move(*this);
    }

    // -----------------------------------------------------------------------
    // .inner_join<RhsSource>(on_predicate)
    // -----------------------------------------------------------------------
    template <typename RhsSource, typename RhsTag = void, typename OnPredicate>
    auto inner_join(OnPredicate &&on) && -> inner_join_result_t<RhsSource, OnPredicate, RhsTag> {
        /*
         * What this function does:
         *   Appends an INNER JOIN clause for RhsEntity with the given ON
         *   predicate.
         *
         * Key types involved:
         *   - join_clause<RhsEntity, OnPredicate, join_kind::inner>: the JOIN
         *     descriptor (join.hpp).
         *   - inner_join_result_t<...>: the returned query state.
         *
         * Preconditions:
         *   - RhsEntity must be registered in the storage_t passed to to_sql().
         *   - on must be a valid predicate (typically an eq_expr comparing two
         *     column_refs).
         *
         * Source forms accepted (same rules as .from()):
         *   - .inner_join<Entity>(on)
         *   - .inner_join<Entity, Tag>(on)
         *   - .inner_join<table_instance<Entity, Tag>>(on)
         *   Mixing table_instance with a separate Tag is a compile error.
         *
         */
        static_assert(!detail::names_aggregate<OnPredicate>(), "an aggregate cannot be used in an ON predicate");
        using JoinSource = detail::qualify_source_t<RhsSource, RhsTag>;
        using JoinT = join_clause<JoinSource, std::remove_cvref_t<OnPredicate>, join_kind::inner>;
        auto new_join = std::tuple_cat(std::move(joins), std::make_tuple(JoinT{std::forward<OnPredicate>(on)}));
        return {std::move(selected),
                std::move(where_pred),
                std::move(order_cols),
                std::move(new_join),
                std::move(group_cols),
                std::move(having_pred),
                limit_n,
                offset_n};
    }

    // -----------------------------------------------------------------------
    // .left_join<RhsSource>(on_predicate)
    // -----------------------------------------------------------------------
    template <typename RhsSource, typename RhsTag = void, typename OnPredicate>
    auto left_join(OnPredicate &&on) && -> left_join_result_t<RhsSource, OnPredicate, RhsTag> {
        /*
         * What this function does:
         *   Appends a LEFT JOIN clause for RhsEntity with the given ON
         *   predicate.
         *
         * Key types involved:
         *   - join_clause<RhsEntity, OnPredicate, join_kind::left>: the JOIN
         *     descriptor (join.hpp).
         *   - left_join_result_t<...>: the returned query state.
         *
         * Preconditions:
         *   - RhsEntity must be registered in the storage_t passed to to_sql().
         *   - on must be a valid predicate (typically an eq_expr comparing two
         *     column_refs).
         *
         * Source forms accepted: see .inner_join() above.
         */
        static_assert(!detail::names_aggregate<OnPredicate>(), "an aggregate cannot be used in an ON predicate");
        using JoinSource = detail::qualify_source_t<RhsSource, RhsTag>;
        using JoinT = join_clause<JoinSource, std::remove_cvref_t<OnPredicate>, join_kind::left>;
        auto new_join = std::tuple_cat(std::move(joins), std::make_tuple(JoinT{std::forward<OnPredicate>(on)}));
        return {std::move(selected),
                std::move(where_pred),
                std::move(order_cols),
                std::move(new_join),
                std::move(group_cols),
                std::move(having_pred),
                limit_n,
                offset_n};
    }

    // -----------------------------------------------------------------------
    // .to_command(db), .to_sql(db), .params(db)
    // -----------------------------------------------------------------------
    // Renders the query once. Fails when it names an unmapped member or holds a
    // value that its codec cannot encode.
    template<typename... Tables>
    [[nodiscard]] auto to_command(const storage_t<Tables...> &db) const -> std::expected<sql_command, pg::error> {
        serialize_context ctx{};
        auto sql = render(db, ctx);
        return detail::finish_command(std::move(sql), std::move(ctx));
    }

    // The SQL alone, for inspection. Prefer to_command(), which reports errors.
    template<typename... Tables>
    [[nodiscard]] auto to_sql(const storage_t<Tables...> &db) const -> std::string {
        serialize_context ctx{};
        return render(db, ctx);
    }

    // The parameters behind $1, $2, … in the order to_command() numbers them.
    template<typename... Tables>
    [[nodiscard]] auto params(const storage_t<Tables...> &db) const -> std::expected<sql_parameters, pg::error> {
        return detail::command_parameters(to_command(db));
    }

private:
    template <typename Clause>
    auto append_order(Clause clause) && -> with_order_t<Clause> {
        return {std::move(selected),
                std::move(where_pred),
                std::tuple_cat(std::move(order_cols), std::tuple<Clause>{clause}),
                std::move(joins),
                std::move(group_cols),
                std::move(having_pred),
                limit_n,
                offset_n};
    }

    template<typename... Tables>
    [[nodiscard]] auto render(const storage_t<Tables...> &db, serialize_context &ctx) const -> std::string {
        static_assert(!std::is_same_v<FromEntity, std::monostate>,
                      "to_sql function requires .from<Source>() before serialisation");

        static_assert(std::tuple_size_v<Selected> > 0,
                      "select_query::to_sql() requires at least one selected expression");

        static_assert(!detail::has_repeated_source<sources>,
                      "the same entity is a source twice: tell its instances apart with table_instance");
        static_assert(!detail::has_repeated_tag_alias<sources>, "two sources of a query have the same Tag::alias");
        static_assert(detail::joins_are_in_order<from_source, Joins>,
                      "an ON predicate names an entity that is not joined yet: it may name the FROM entity, the "
                      "entities joined before it, and the one it joins");
        static_assert(detail::all_name_only<Selected, sources> && detail::names_only<WherePred, sources>() &&
                          detail::all_name_only<OrderBy, sources> && detail::all_name_only<GroupBy, sources> &&
                          detail::names_only<HavingPred, sources>(),
                      "the query names an entity that is not among its sources: the FROM entity and the ones it joins");

        ctx.aliases = detail::assign_aliases(std::type_identity<sources>{}, db);

        std::string sql = "SELECT ";

        // `selected` is a heterogeneous tuple of SELECT expressions
        // (column_ref, aggregate nodes, all_columns_t markers). `std::apply`
        // expands the tuple in declaration order so each element can be
        // dispatched at compile time via `if constexpr`. The single
        // `emit_separator` helper centralises comma placement so every leaf
        // (including each column expanded out of an all_columns_t marker)
        // inserts at most one preceding ", ".
        bool first_select = true;
        auto emit_separator = [&] {
            if (!first_select) {
                sql += ", ";
            }
            first_select = false;
        };

        std::apply(
            [&](const auto &...exprs) {
                auto append_select = [&](const auto &expr) {
                    using Expr = std::remove_cvref_t<decltype(expr)>;
                    if constexpr (is_aggregate<Expr>) {
                        emit_separator();
                        sql += serialize_aggregate(expr, db, ctx);
                    } else if constexpr (is_column_ref<Expr>) {
                        emit_separator();
                        sql += serialize_column_ref(expr, db, ctx);
                    } else if constexpr (is_all_columns_v<Expr>) {
                        using AllEntity = typename Expr::entity_type;
                        using AllTag = typename Expr::tag_type;
                        const auto &table = db.template get_table<AllEntity>();
                        table.for_each_column([&](const auto &col) {
                            emit_separator();
                            sql += serialize_column_ref(detail::tagged_column_ref<AllTag>(col.member_ptr), db, ctx);
                        });
                    } else {
                        static_assert(detail::always_false<Expr>,
                                      "select_query::to_sql(): unsupported SELECT expression");
                    }
                };

                (append_select(exprs), ...);
            },
            selected);
        const auto &from_table = db.template get_table<FromEntity>();
        sql += " FROM ";
        sql += detail::quote_table_name(from_table.name);
        sql += " ";
        sql += detail::alias_in<from_source>(ctx, from_table.name);

        // Emit JOINs before WHERE so placeholders produced by ON predicates
        // occupy the leading slots in ctx.
        if constexpr (std::tuple_size_v<Joins> > 0) {
            std::apply(
                [&](const auto &...join_nodes) {
                    auto append_join = [&](const auto &join_node) {
                        using Join = std::remove_cvref_t<decltype(join_node)>;
                        using JoinEntity = typename Join::rhs_entity_type;
                        const auto &join_table = db.template get_table<JoinEntity>();

                        sql += " ";
                        if constexpr (Join::kind == join_kind::inner) {
                            sql += "INNER JOIN ";
                        } else if constexpr (Join::kind == join_kind::left) {
                            sql += "LEFT JOIN ";
                        } else if constexpr (Join::kind == join_kind::right) {
                            sql += "RIGHT JOIN ";
                        } else if constexpr (Join::kind == join_kind::full) {
                            sql += "FULL JOIN ";
                        } else {
                            static_assert(detail::always_false<Join>, "select_query::to_sql(): unsupported join kind");
                        }

                        sql += detail::quote_table_name(join_table.name);
                        sql += " ";
                        sql += detail::alias_in<typename Join::source_type>(ctx, join_table.name);
                        sql += " ON ";
                        sql += serialize_predicate(join_node.on, db, ctx);
                    };

                    (append_join(join_nodes), ...);
                },
                joins);
        }
        // WHERE reuses predicate serialization so SQL emission and parameter
        // collection stay coupled through the same ctx state.
        if constexpr (!std::is_same_v<WherePred, std::monostate>) {
            sql += " WHERE ";
            sql += serialize_predicate(where_pred, db, ctx);
        }

        if constexpr (std::tuple_size_v<GroupBy> > 0) {
            sql += " GROUP BY ";
            std::apply(
                [&](const auto &first, const auto &...rest) {
                    sql += serialize_column_ref(first, db, ctx);
                    ((sql += ", " + serialize_column_ref(rest, db, ctx)), ...);
                },
                group_cols);
        }

        if constexpr (!std::is_same_v<HavingPred, std::monostate>) {
            sql += " HAVING ";
            sql += serialize_predicate(having_pred, db, ctx);
        }

        // For a column, ORDER BY stores the raw member pointer; wrap it in a
        // temporary column_ref so it can reuse the qualified-column serializer.
        if constexpr (std::tuple_size_v<OrderBy> > 0) {
            sql += " ORDER BY ";
            bool first_order = true;

            std::apply(
                [&](const auto &...clauses) {
                    auto append_order = [&](const auto &clause) {
                        using Clause = std::remove_cvref_t<decltype(clause)>;
                        if (!first_order) {
                            sql += ", ";
                        }

                        if constexpr (is_specialization_of<detail::aggregate_order, Clause>) {
                            sql += serialize_aggregate(clause.aggregate, db, ctx);
                        } else {
                            using OrderTag = typename Clause::tag_type;
                            sql += serialize_column_ref(detail::tagged_column_ref<OrderTag>(clause.col), db, ctx);
                        }
                        sql += (clause.ascending ? " ASC" : " DESC");
                        first_order = false;
                    };

                    (append_order(clauses), ...);
                },
                order_cols);
        }

        // Parameters, so that every page of a query is the same statement.
        if (limit_n.has_value()) {
            sql += " LIMIT ";
            sql += detail::bind_row_count(*limit_n, ctx);
        }

        if (offset_n.has_value()) {
            sql += " OFFSET ";
            sql += detail::bind_row_count(*offset_n, ctx);
        }

        return sql;
    }
};

// ---------------------------------------------------------------------------
// User-facing alias: select_query<ColRefs...>
// Initial state: no FROM, joins or other clauses.
// ---------------------------------------------------------------------------

template <typename... Selected>
using select_query =
    select_query_impl<std::tuple<Selected...>, std::monostate, std::monostate, std::tuple<>, std::tuple<>, void>;

// ---------------------------------------------------------------------------
// Factory: atlas::select(args...)
// ---------------------------------------------------------------------------

template <typename T>
using select_expr_t = decltype(detail::normalize_select_col(std::declval<T>()));

template <typename... Args>
constexpr auto select(Args &&...args) -> select_query<select_expr_t<Args &&>...> {
    /*
     * What this function does:
     *   Creates an empty select_query with the given select expressions.
     *   Raw member pointers are wrapped in column_ref via
     *   detail::normalize_select_col; aggregate nodes and all_columns_t<...>
     *   markers pass through unchanged.
     *
     * Key types involved:
     *   - detail::normalize_select_col: adapter that handles raw member
     *     pointers, aggregate/column_ref types, and all_columns_t<...>
     *     markers uniformly.
     *
     * Preconditions:
     *   - At least one argument must be provided.
     *   - Each argument must be either a member pointer, an is_aggregate
     *     type, an is_column_ref type, or an all_columns_t<...> marker.
     *
     * Postconditions:
     *   - Returned select_query carries all provided select expressions.
     *
     * Pitfalls:
     *   - Do not call normalize_select_col twice; compute the tuple in one pass.
     */
    static_assert(sizeof...(Args) > 0, "atlas::select() requires at least one column or aggregate");

    return {std::make_tuple(detail::normalize_select_col(std::forward<Args>(args))...),
            {},
            {},
            {},
            {},
            {},
            std::nullopt,
            std::nullopt};
}

// ---------------------------------------------------------------------------
// Factory: atlas::all<Entity>()
// ---------------------------------------------------------------------------

template <typename Source, typename Tag = void>
constexpr auto all() -> all_columns_t<detail::qualify_source_t<Source, Tag>> {
    /*
     * What this function does:
     *   Returns the all_columns_t marker so it can be passed to select() as
     *   one of several SELECT expressions, e.g.:
     *
     *     atlas::select(atlas::all<User>(), &Post::title)
     *         .from<User>()
     *         .inner_join<Post>(...)
     *
     *   For a plain "SELECT * FROM Entity" prefer atlas::select_all<Entity>(),
     *   which also stamps the FROM clause for you.
     */
    return {};
}

// ---------------------------------------------------------------------------
// Factory: atlas::select_all<Entity>()
// ---------------------------------------------------------------------------

template <typename Source, typename Tag = void>
constexpr auto select_all() {
    /*
     * What this function does:
     *   Builds a "SELECT * FROM Entity" query in one step. The all_columns_t
     *   marker is expanded during SQL serialization into Entity's full column
     *   list (in table declaration order), and the FromEntity template
     *   parameter is pre-stamped so calling .from<Entity>() is unnecessary.
     *
     *   Further chaining (.where, .order_by, .limit, .offset, .inner_join,
     *   .left_join) is supported and behaves exactly as on a query produced
     *   by atlas::select(...).from<Entity>().
     *
     * Preconditions:
     *   - Entity must be registered in the storage_t passed to to_sql().
     *
     * Postconditions:
     *   - to_sql(db) expands the marker into the mapped column list and
     *     emits "FROM <table> <alias>".
     *
     * Pitfalls:
     *   - Not emitted as a raw SQL '*'. Explicit column expansion keeps
     *     serialization type-aware and preserves deterministic column order.
     *   - Calling .from<Other>() afterwards replaces the FROM entity, so
     *     Entity then has to be joined or the query does not compile.
     */
    using SourceT = detail::qualify_source_t<Source, Tag>;
    using Entity = detail::source_entity_t<SourceT>;
    using SourceTag = detail::source_tag_t<SourceT>;
    using AllColumns = all_columns_t<SourceT>;
    using query_t =
        select_query_impl<std::tuple<AllColumns>, Entity, std::monostate, std::tuple<>, std::tuple<>, SourceTag>;
    return query_t{std::make_tuple(AllColumns{}), {}, {}, {}, {}, {}, std::nullopt, std::nullopt};
}

} // namespace atlas
