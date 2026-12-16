#pragma once
//
// UPDATE query builder.
//
// Usage:
//   atlas::update<User>().set(&User::name, "Alice2").where(atlas::eq(&User::id, 1))
// Serialises to:
//   "UPDATE users SET name = $1 WHERE id = $2"
//   params: {"Alice2", "1"}
//
// SetClauses accumulates detail::set_clause<ColRef, Lit> nodes as .set()
// is called; WherePred is std::monostate until .where() is called.

#include <expected>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>

#include "atlas/detail/type_utils.hpp"
#include "atlas/query/expr.hpp"
#include "atlas/query/insert.hpp"
#include "atlas/query/predicate.hpp"
#include "atlas/query/sql_serialize.hpp"
#include "atlas/schema/storage.hpp"

namespace atlas {

template<typename Entity, typename T>
using update_set_clause = detail::set_clause<column_ref<Entity, T>, literal<T>>;

template<typename Entity, typename SetClauses, typename T>
using update_set_clauses_t = detail::tuple_append_t<SetClauses, update_set_clause<Entity, T>>;

// ---------------------------------------------------------------------------
// update_query_impl
// ---------------------------------------------------------------------------

template<typename Entity, typename SetClauses = std::tuple<>, typename WherePred = std::monostate>
struct update_query_impl {

    SetClauses set_clauses;
    WherePred       where_pred;

    // -----------------------------------------------------------------------
    // .set(col, val)
    // -----------------------------------------------------------------------
    template<typename T>
    auto set(T Entity::* col, T val) && -> update_query_impl<Entity, update_set_clauses_t<Entity, SetClauses, T>, WherePred>
    {
        /*
         * What this function does:
         *   Appends a SET clause to the UPDATE, pairing the column reference
         *   with its new value.
         *
         * Key types involved:
         *   - detail::set_clause: defined in insert.hpp; reused here.
         *   - detail::tuple_append_t: grows the tuple (detail/type_utils.hpp).
         *
         * Preconditions:
         *   - At least one .set() call is required before to_sql().
         *   - col must be registered in the table for Entity.
         *
         * Postconditions:
         *   - SetClauses has one additional element.
         *
         */
        using SetClause = update_set_clause<Entity, T>;
        auto new_clauses = std::tuple_cat(
            std::move(set_clauses),
            std::make_tuple(SetClause{column_ref<Entity,T>{col}, literal<T>{std::move(val)}})
        );
        return {std::move(new_clauses), std::move(where_pred)};
    }

    // -----------------------------------------------------------------------
    // .where(predicate)
    // -----------------------------------------------------------------------
    template<typename Predicate> 
    requires is_predicate<Predicate>
    auto where(Predicate&& pred) && -> update_query_impl<Entity, SetClauses, detail::combined_predicate_t<WherePred, Predicate>>
    {
        /*
         * What this function does:
         *   Attaches a WHERE predicate to the UPDATE. Calling it again narrows
         *   the statement: both predicates must hold.
         *
         * Preconditions:
         *   - pred must satisfy is_predicate<Predicate>.
         *
         * Pitfalls:
         *   - Omitting .where() produces "UPDATE … SET … " with no WHERE clause,
         *     which updates every row.  Consider a compile-time static_assert or
         *     runtime assertion to guard against accidental full-table updates.
         *
         */
        return {
            std::move(set_clauses),
            detail::combine_predicates(std::move(where_pred), std::forward<Predicate>(pred))
        };
    }

    // -----------------------------------------------------------------------
    // .to_command(db), .to_sql(db), .params(db)
    // -----------------------------------------------------------------------
    // Renders the query once. Fails when it names an unmapped member or holds a
    // value that its codec cannot encode.
    template<typename... Tables>
    [[nodiscard]] auto to_command(const storage_t<Tables...> &db) const -> std::expected<sql_command, pg::error> {
        serialize_context ctx{.columns = column_style::bare};
        auto sql = render(db, ctx);
        return detail::finish_command(std::move(sql), std::move(ctx));
    }

    // The SQL alone, for inspection. Prefer to_command(), which reports errors.
    template<typename... Tables>
    [[nodiscard]] auto to_sql(const storage_t<Tables...> &db) const -> std::string {
        serialize_context ctx{.columns = column_style::bare};
        return render(db, ctx);
    }

    // The parameters behind $1, $2, … in the order to_command() numbers them.
    template<typename... Tables>
    [[nodiscard]] auto params(const storage_t<Tables...> &db) const -> std::expected<sql_parameters, pg::error> {
        return detail::command_parameters(to_command(db));
    }

private:
    template<typename... Tables>
    [[nodiscard]] auto render(const storage_t<Tables...> &db, serialize_context &ctx) const -> std::string {
        static_assert(std::tuple_size_v<SetClauses> > 0, "update_query::to_sql() requires at least one .set() call");

        const auto& table = db.template get_table<Entity>();

        std::string set_list;
        bool first = true;
        std::apply([&](const auto&... clauses) {
            auto append_clause = [&](const auto& clause) {
                if (!first) {
                    set_list += ", ";
                }
                set_list += serialize_column_ref(clause.col, db, ctx);
                set_list += " = ";
                set_list += ctx.bind(clause.val.value);
                first = false;
            };

            (append_clause(clauses), ...);
        }, set_clauses);

        std::string sql = "UPDATE " + detail::quote_table_name(table.name) + " SET " + set_list;
        // Optional WHERE clause
        if constexpr (!std::is_same_v<WherePred, std::monostate>) {
            sql += " WHERE " + serialize_predicate(where_pred, db, ctx);
        }

        return sql;
    }
};

// ---------------------------------------------------------------------------
// User-facing alias
// ---------------------------------------------------------------------------

template<typename Entity>
using update_query = update_query_impl<Entity, std::tuple<>, std::monostate>;

// ---------------------------------------------------------------------------
// Factory: atlas::update<Entity>()
// ---------------------------------------------------------------------------

template<typename Entity>
constexpr auto update() -> update_query<Entity>
{
    /*
     * What this function does:
     *   Returns a default-constructed update_query ready for .set() and
     *   .where() calls.
     */
    return update_query<Entity>{};
}

} // namespace atlas
