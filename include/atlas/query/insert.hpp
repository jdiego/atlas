#pragma once
//
// INSERT query builder.
//
// Two modes are supported, and a query uses only one of them:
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
// accumulates (column_ref, literal) pairs as .set() is called, and FullObject
// tells whether .value() was.

#include <expected>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>

#include "atlas/detail/type_utils.hpp"
#include "atlas/query/comparison.hpp"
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

// Value is the literal that keeps the value of the column.
template <typename Entity, typename T, typename Value = literal<T>>
using insert_set_clause = detail::set_clause<column_ref<Entity, T>, Value>;

template <typename Entity, typename SetClauses, typename T, typename Value = literal<T>>
using insert_set_clauses_t = detail::tuple_append_t<SetClauses, insert_set_clause<Entity, T, Value>>;

// ---------------------------------------------------------------------------
// insert_query_impl
// ---------------------------------------------------------------------------

template <typename Entity, typename SetClauses = std::tuple<>, bool FullObject = false>
struct insert_query_impl {

    SetClauses set_clauses;

    // True after .value(): every non-generated column of the table is then
    // serialised from entity_val, and set_clauses is empty.
    static constexpr bool full_object_mode = FullObject;
    std::conditional_t<FullObject, Entity, std::monostate> entity_val;

    // -----------------------------------------------------------------------
    // .value(entity)
    // -----------------------------------------------------------------------
    // Full-object insert: every column the database does not generate is included.
    // The query keeps a copy of the entity.
    auto value(const Entity &entity) && -> insert_query_impl<Entity, std::tuple<>, true> {
        static_assert(!FullObject && std::tuple_size_v<SetClauses> == 0,
                      "an insert takes either value() or set(), and value() only once");
        return {{}, entity};
    }

    // -----------------------------------------------------------------------
    // .set(col, val)
    // -----------------------------------------------------------------------
    // Partial insert: gives one column its value. comparison.hpp says which
    // values a column accepts. A nullable column also accepts std::nullopt and
    // optional values. V defaults to T so that .set(&Entity::member, {}) works.
    template <typename T, typename V = T>
    auto set(T Entity::*col, V &&val) && {
        static_assert(!FullObject, "an insert takes either value() or set(), and value() only once");
        static_assert(!std::is_member_object_pointer_v<std::remove_cvref_t<V>> && !is_column_ref<V>,
                      "insert().set() takes a value, not a column");
        using Value = decltype(detail::make_assignment<T>(std::forward<V>(val)));
        using Clause = insert_set_clause<Entity, T, Value>;
        return insert_query_impl<Entity, insert_set_clauses_t<Entity, SetClauses, T, Value>>{
            std::tuple_cat(
                std::move(set_clauses),
                std::make_tuple(Clause{column_ref<Entity, T>{col}, detail::make_assignment<T>(std::forward<V>(val))})),
            {}};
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
        auto append = [&](const std::string &column, const std::string &placeholder) {
            if (!first) {
                cols += ", ";
                vals += ", ";
            }
            cols += column;
            vals += placeholder;
            first = false;
        };

        if constexpr (FullObject) {
            // As session::insert: the database assigns generated columns.
            table.for_each_column([&](const auto& col) {
                using column_type = std::remove_cvref_t<decltype(col)>;
                if constexpr (!column_type::template has_constraint<generated_t>()) {
                    append(detail::quote_identifier(col.name), ctx.bind(col.get(entity_val)));
                }
            });
        } else {
            std::apply(
                [&](const auto &...clauses) {
                    (append(serialize_column_ref(clauses.col, db, ctx),
                            ctx.template bind_as<typename decltype(clauses.col)::value_type>(clauses.val.value)),
                     ...);
                },
                set_clauses);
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
