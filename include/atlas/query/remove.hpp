#pragma once
//
// DELETE query builder.
//
// Usage:
//   atlas::remove<User>().where(atlas::eq(&User::id, 1))
//
// Serialises to:
//   "DELETE FROM users WHERE id = $1"
//   params: {"1"}
//
// Predicate is std::monostate when no .where() has been called, which
// produces a full-table DELETE — serialise with a warning comment.

#include <expected>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>

#include "atlas/query/predicate.hpp"
#include "atlas/query/sql_serialize.hpp"
#include "atlas/schema/storage.hpp"

namespace atlas {

// ---------------------------------------------------------------------------
// remove_query
// ---------------------------------------------------------------------------

template<typename Entity, typename Predicate = std::monostate>
struct remove_query {

    Predicate where_pred;

    // -----------------------------------------------------------------------
    // .where(predicate)
    // -----------------------------------------------------------------------
    // Calling it again narrows the statement: both predicates must hold.
    template<typename P> requires is_predicate<P>
    auto where(P&& p) && -> remove_query<Entity, detail::combined_predicate_t<Predicate, P>>
    {
        static_assert(!detail::names_aggregate<P>(), "an aggregate cannot be used in where()");
        return {detail::combine_predicates(std::move(where_pred), std::forward<P>(p))};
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
        std::string sql = "DELETE FROM " + detail::quote_table_name(table.name);
        if constexpr (!std::is_same_v<Predicate, std::monostate>) {
            sql += " WHERE " + serialize_predicate(where_pred, db, ctx);
        }
        return sql;
    }
};

// ---------------------------------------------------------------------------
// Factory: atlas::remove<Entity>()
// ---------------------------------------------------------------------------

template<typename Entity>
constexpr auto remove() -> remove_query<Entity>
{
    /*
     * What this function does:
     *   Returns a default-constructed remove_query with no WHERE predicate.
     */
    return remove_query<Entity>{};
}

} // namespace atlas
