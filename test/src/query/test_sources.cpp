// The aliases a query gives its sources, and which sources it has.

#include <boost/ut.hpp>

#include "atlas/query/predicate.hpp"
#include "atlas/query/select.hpp"
#include "atlas/schema/column.hpp"
#include "atlas/schema/storage.hpp"
#include "atlas/schema/table.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>

namespace ut = boost::ut;

namespace sources_fixture {

struct Member {
    std::int64_t id{};
    std::int64_t sponsor_id{};
};
struct Role {
    std::int64_t member_id{};
};
struct Upload {
    std::int64_t member_id{};
};
struct Post {
    std::int64_t member_id{};
};

struct as_u2 {
    static constexpr std::string_view alias = "u2";
};
struct as_u {
    static constexpr std::string_view alias = "u";
};
struct as_capital_u {
    static constexpr std::string_view alias = "U";
};
struct sponsor {};

[[nodiscard]] constexpr auto make_db() {
    return atlas::make_storage(
        atlas::make_table<Member>("users", atlas::make_column("id", &Member::id),
                                  atlas::make_column("sponsor_id", &Member::sponsor_id)),
        atlas::make_table<Role>("user_roles", atlas::make_column("member_id", &Role::member_id)),
        atlas::make_table<Upload>("uploads", atlas::make_column("member_id", &Upload::member_id)),
        atlas::make_table<Post>("posts", atlas::make_column("member_id", &Post::member_id)));
}

} // namespace sources_fixture

ut::suite<"query/sources"> query_sources_suite = [] {
    using namespace ut;
    using namespace sources_fixture;
    using atlas::col;
    using atlas::table_instance;

    "sources without a clash keep their first letter"_test = [] {
        const auto sql = atlas::select(&Member::id, &Post::member_id)
                             .from<Member>()
                             .inner_join<Post>(col(&Post::member_id) == col(&Member::id))
                             .to_sql(make_db());
        expect(sql == R"(SELECT u."id", p."member_id" FROM "users" u INNER JOIN "posts" p ON p."member_id" = u."id")")
            << sql;
    };

    "later sources with the same letter are numbered everywhere"_test = [] {
        const auto sql = atlas::select(atlas::all<Member>(), atlas::count(&Role::member_id), &Upload::member_id)
                             .from<Member>()
                             .inner_join<Role>(col(&Role::member_id) == col(&Member::id))
                             .left_join<Upload>(col(&Upload::member_id) == col(&Role::member_id))
                             .where(col(&Role::member_id) > 1 && col(&Upload::member_id).is_not_null())
                             .order_by(&Upload::member_id)
                             .order_by(&Member::id)
                             .to_sql(make_db());
        expect(sql == R"(SELECT u."id", u."sponsor_id", COUNT(u2."member_id"), u3."member_id" FROM "users" u )"
                      R"(INNER JOIN "user_roles" u2 ON u2."member_id" = u."id" )"
                      R"(LEFT JOIN "uploads" u3 ON u3."member_id" = u2."member_id" )"
                      R"(WHERE (u2."member_id" > $1 AND u3."member_id" IS NOT NULL) )"
                      R"(ORDER BY u3."member_id" ASC, u."id" ASC)")
            << sql;
    };

    "a number skips an alias that a tag sets"_test = [] {
        using role = table_instance<Role, as_u2>;
        const auto sql = atlas::select(&Member::id)
                             .from<Member>()
                             .inner_join<Upload>(col(&Upload::member_id) == col(&Member::id))
                             .inner_join<role>(col<role>(&Role::member_id) == col(&Member::id))
                             .to_sql(make_db());
        expect(sql == R"(SELECT u."id" FROM "users" u INNER JOIN "uploads" u3 ON u3."member_id" = u."id" )"
                      R"(INNER JOIN "user_roles" u2 ON u2."member_id" = u."id")")
            << sql;
    };

    "a source gives way to a tag's alias, whatever its case"_test = [] {
        using lower = table_instance<Post, as_u>;
        using upper = table_instance<Post, as_capital_u>;
        const auto with_lower = atlas::select(&Member::id)
                                    .from<Member>()
                                    .inner_join<lower>(col<lower>(&Post::member_id) == col(&Member::id))
                                    .to_sql(make_db());
        expect(with_lower == R"(SELECT u2."id" FROM "users" u2 INNER JOIN "posts" u ON u."member_id" = u2."id")")
            << with_lower;
        const auto with_upper = atlas::select(&Member::id)
                                    .from<Member>()
                                    .inner_join<upper>(col<upper>(&Post::member_id) == col(&Member::id))
                                    .to_sql(make_db());
        expect(with_upper == R"(SELECT u2."id" FROM "users" u2 INNER JOIN "posts" U ON U."member_id" = u2."id")")
            << with_upper;
    };

    "a tag without an alias is numbered too"_test = [] {
        using sponsors = table_instance<Member, sponsor>;
        const auto sql = atlas::select(&Member::id, col<sponsors>(&Member::id))
                             .from<Member>()
                             .left_join<sponsors>(col(&Member::sponsor_id) == col<sponsors>(&Member::id))
                             .to_sql(make_db());
        expect(sql == R"(SELECT u."id", u2."id" FROM "users" u LEFT JOIN "users" u2 ON u."sponsor_id" = u2."id")")
            << sql;
    };

    "a query knows its sources"_test = [] {
        const auto query = atlas::select(&Member::id)
                               .from<Member>()
                               .inner_join<Role>(col(&Role::member_id) == col(&Member::id))
                               .left_join<Post>(col(&Post::member_id) == col(&Member::id));
        static_assert(std::is_same_v<decltype(query)::sources, std::tuple<Member, Role, Post>>);
        static_assert(std::is_same_v<decltype(query)::left_joined_sources, std::tuple<Post>>);
        expect(true);
    };
};
