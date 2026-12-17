#pragma once
//
// INSERT query builder.
//
// Two modes are supported:
//
//   Full-object: atlas::insert<User>().value(user_instance)
//     Every column the database does not generate is included, in declaration
//     order.
//     The parameter list follows the table declaration order.
//
//   Partial / column-by-column:
//     atlas::insert<User>().set(&User::name, "Bob").set(&User::email, "b@c.com")
//     Only the explicitly set columns appear in the INSERT; others are omitted.
//     This is useful for tables with DEFAULT or auto-generated columns.
//
// Both modes share insert_query_impl; the SetClauses template parameter
// accumulates (column_ref, literal) pairs as .set() is called.

#include <expected>
#include <optional>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>

#include "atlas/detail/type_utils.hpp"
#include "atlas/query/expr.hpp"
#include "atlas/query/sql_serialize.hpp"
#include "atlas/schema/constraints.hpp"
#include "atlas/schema/storage.hpp"

namespace atlas {


// ---------------------------------------------------------------------------
// Internal: set_clause<ColRef, Lit>
// ---------------------------------------------------------------------------

namespace detail {

template<typename ColRef, typename Lit>
struct set_clause {
    ColRef col;
    Lit    val;
};

} // namespace detail

// ---------------------------------------------------------------------------
// Insert SET clause aliases
// ---------------------------------------------------------------------------

template<typename Entity, typename T>
using insert_set_clause = detail::set_clause<column_ref<Entity, T>, literal<T>>;

template<typename Entity, typename SetClauses, typename T>
using insert_set_clauses_t = detail::tuple_append_t<SetClauses, insert_set_clause<Entity, T>>;

// ---------------------------------------------------------------------------
// insert_query_impl
// ---------------------------------------------------------------------------

template<typename Entity, typename SetClauses = std::tuple<>>
struct insert_query_impl {

    SetClauses set_clauses;

    // full-object mode flag: set by .value()
    // When true, every non-generated column of the table is serialised;
    // set_clauses is ignored.
    bool full_object_mode = false;
    std::optional<Entity> entity_val;

    // -----------------------------------------------------------------------
    // .value(entity)
    // -----------------------------------------------------------------------
    // Full-object insert: every column the database does not generate is included.
    // Returns a new query tagged for full-object mode.
    auto value(const Entity& entity) && -> insert_query_impl<Entity, SetClauses>
    {
        /*
         * What this function does:
         *   Stores the entity and marks the query for full-object serialisation.
         *   to_sql will serialise the stored entity using the table column order.
         *
         * Preconditions:
         *   - .value() and .set() are mutually exclusive; do not call both.
         *
         * Postconditions:
         *   - full_object_mode == true.
         *   - entity_val holds a copy of entity.
         *
         * Pitfalls:
         *   - The Entity copy may be expensive for large structs; consider
         *     storing only the parameter strings instead of the entity.
         *
         */
        entity_val = entity;
        full_object_mode = true;
        return std::move(*this);
    }

    // -----------------------------------------------------------------------
    // .set(col, val)
    // -----------------------------------------------------------------------
    // Partial insert: bind one column at a time.
    template<typename T>
    auto set(T Entity::* col, T val) && 
        -> insert_query_impl<Entity, insert_set_clauses_t<Entity, SetClauses, T>>
    {
        /*
         * What this function does:
         *   Appends a (column_ref, literal) pair to the partial column list.
         *
         * Key types involved:
         *   - detail::set_clause: pairs the column reference with its value.
         *   - detail::tuple_append_t: grows the SetClauses by one element.
         *
         * Preconditions:
         *   - .set() must not be mixed with .value().
         *   - col must be registered in the table_t for Entity.
         *
         * Postconditions:
         *   - SetClauses has one more element.
         *
         */ 
        using SetClause = insert_set_clause<Entity, T>;
        auto new_clauses = std::tuple_cat(
            std::move(set_clauses),
            std::make_tuple(SetClause{column_ref<Entity,T>{col}, literal<T>{std::move(val)}})
        );
        return {std::move(new_clauses), false, std::nullopt};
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
        const auto& table = db.template get_table<Entity>();

        std::string cols;
        std::string vals;
        bool first = true;
        auto append_binding = [&](const std::string& column, const auto& value) {
            if (!first) {
                cols += ", ";
                vals += ", ";
            }
            cols += column;
            vals += ctx.bind(value);
            first = false;
        };

        if (full_object_mode) {
            // As session::insert: the database assigns generated columns.
            table.for_each_column([&](const auto& col) {
                using column_type = std::remove_cvref_t<decltype(col)>;
                if constexpr (!column_type::template has_constraint<generated_t>()) {
                    append_binding(detail::quote_identifier(col.name), col.get(*entity_val));
                }
            });
        } else {
            std::apply([&](const auto&... clauses) {
                (append_binding(serialize_column_ref(clauses.col, db, ctx), clauses.val.value), ...);
            }, set_clauses);
        }

        if (cols.empty()) {
            return "INSERT INTO " + detail::quote_table_name(table.name) + " DEFAULT VALUES";
        }
        return "INSERT INTO " + detail::quote_table_name(table.name) + " (" + cols + ") VALUES (" + vals + ")";
    }
};

// ---------------------------------------------------------------------------
// User-facing alias: insert_query<Entity>
// ---------------------------------------------------------------------------

template<typename Entity>
using insert_query = insert_query_impl<Entity, std::tuple<>>;

// ---------------------------------------------------------------------------
// Factory: atlas::insert<Entity>()
// ---------------------------------------------------------------------------

template<typename Entity>
constexpr auto insert() -> insert_query<Entity>
{
    /*
     * What this function does:
     *   Returns a default-constructed insert_query ready for .value() or
     *   .set() calls.
     *
     */
    return insert_query<Entity>{};
}

} // namespace atlas
