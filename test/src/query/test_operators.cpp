// Covers the operator spelling of predicates: each one must build the same node
// as its named function.
#include <boost/ut.hpp>

#include "atlas/query/builder.hpp"
#include "atlas/schema/mapping.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <type_traits>
#include <vector>

namespace ut = boost::ut;

namespace operators_fixture {

struct User {
    std::int64_t id{};
    std::int32_t age{};
    std::string name{};
    std::optional<std::string> email{};
};

constexpr auto atlas_mapping(User *) {
    return atlas::make_table<User>("users", atlas::make_column("id", &User::id, atlas::primary_key()),
                                   atlas::make_column("age", &User::age), atlas::make_column("name", &User::name),
                                   atlas::make_column("email", &User::email));
}

struct manager {
    static constexpr std::string_view alias = "m";
};

template <typename Predicate>
[[nodiscard]] auto where(const Predicate &predicate) -> std::string {
    atlas::serialize_context context;
    return atlas::serialize_predicate(predicate, atlas::make_schema<User>(), context);
}

} // namespace operators_fixture

ut::suite<"query/operators"> query_operators_suite = [] {
    using namespace ut;
    using atlas::col;
    using operators_fixture::User;
    using operators_fixture::where;

    const auto same = [](const auto &spelled, const auto &named) {
        static_assert(std::is_same_v<decltype(spelled), decltype(named)>);
        expect(where(spelled) == where(named)) << where(spelled);
    };

    "comparison operators match the named functions"_test = [&] {
        same(col(&User::age) == 18, atlas::eq(&User::age, 18));
        same(col(&User::age) != 18, atlas::ne(&User::age, 18));
        same(col(&User::age) < 18, atlas::lt(&User::age, 18));
        same(col(&User::age) <= 18, atlas::lte(&User::age, 18));
        same(col(&User::age) > 18, atlas::gt(&User::age, 18));
        same(col(&User::age) >= 18, atlas::gte(&User::age, 18));
        same(col(&User::name) == col(&User::email), atlas::eq(&User::name, &User::email));
        same(col(&User::name) != &User::email, atlas::ne(&User::name, &User::email));
    };

    "eq compares two columns as == does, tagged or not"_test = [&] {
        using operators_fixture::manager;
        same(col(&User::id) == col<manager>(&User::id), atlas::eq(&User::id, col<manager>(&User::id)));
        same(col(&User::id) == col<manager>(&User::id), atlas::eq(col(&User::id), col<manager>(&User::id)));
        same(col<manager>(&User::id) == col(&User::id), atlas::eq(col<manager>(&User::id), &User::id));
        same(col<manager>(&User::id) == col(&User::id), atlas::eq(col<manager>(&User::id), col(&User::id)));
        same(col<manager>(&User::id) == col<manager>(&User::id),
             atlas::eq(col<manager>(&User::id), col<manager>(&User::id)));
        same(col(&User::name) == col(&User::email), atlas::eq(&User::name, col(&User::email)));

        const auto sql = where(atlas::eq(&User::id, col<manager>(&User::id)));
        expect(sql == R"(u."id" = m."id")") << sql;
    };

    "column members match the named functions"_test = [&] {
        same(col(&User::email).is_null(), atlas::is_null(&User::email));
        same(col(&User::email).is_not_null(), atlas::is_not_null(&User::email));
        same(col(&User::email).like("D%"), atlas::like(&User::email, "D%"));
        same(col(&User::age).in(std::vector{1, 2}), atlas::in(&User::age, std::vector{1, 2}));
        same(col(&User::age).in({1, 2}), atlas::in(&User::age, std::vector{1, 2}));
        same(col(&User::name).in({"a", "b"}), atlas::in(&User::name, std::vector{"a", "b"}));
    };

    "predicates combine with C++ precedence"_test = [] {
        const auto adult = col(&User::age) >= 18;
        const auto sql =
            where((adult && col(&User::name) == "Ana") || !(col(&User::id) == 3 && col(&User::email).is_null()));
        expect(sql == R"(((u."age" >= $1 AND u."name" = $2) OR NOT ((u."id" = $3 AND u."email" IS NULL))))") << sql;
    };

    "operators keep the tag of a self-join column"_test = [] {
        const auto sql = where(col<operators_fixture::manager>(&User::id) == col(&User::id));
        expect(sql == R"(m."id" = u."id")") << sql;
    };

    "order_by takes a column and its direction"_test = [] {
        const auto sql = atlas::select(&User::id)
                             .from<User>()
                             .order_by(col(&User::name).desc())
                             .order_by(col(&User::age).asc())
                             .order_by(col(&User::id))
                             .to_sql(atlas::make_schema<User>());
        expect(sql.ends_with(R"(ORDER BY u."name" DESC, u."age" ASC, u."id" ASC)")) << sql;
    };
};
