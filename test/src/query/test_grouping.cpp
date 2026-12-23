#include <boost/ut.hpp>

#include "atlas/atlas.hpp"

#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace ut = boost::ut;

namespace grouping_fixture {

struct Player {
    std::int64_t id{};
    std::string name{};
    std::int16_t level{};
    std::int16_t grade{}; // the same type as level, so only the member tells them apart
    float ratio{};
    std::optional<std::int32_t> rank{};
};

constexpr auto atlas_mapping(Player *) {
    return atlas::make_table<Player>(
        "players", atlas::make_column("id", &Player::id, atlas::primary_key()),
        atlas::make_column("name", &Player::name), atlas::make_column("level", &Player::level),
        atlas::make_column("grade", &Player::grade), atlas::make_column("ratio", &Player::ratio),
        atlas::make_column("rank", &Player::rank));
}

struct Match {
    std::int64_t id{};
    std::int64_t player_id{};
};

constexpr auto atlas_mapping(Match *) {
    return atlas::make_table<Match>("matches", atlas::make_column("id", &Match::id, atlas::primary_key()),
                                    atlas::make_column("player_id", &Match::player_id));
}

struct rival {
    static constexpr std::string_view alias = "r";
};

constexpr auto schema = atlas::make_schema<Player, Match>();

[[nodiscard]] auto levels() {
    return atlas::select(&Player::level).from<Player>().group_by(&Player::level);
}

} // namespace grouping_fixture

ut::suite<"query/grouping"> query_grouping_suite = [] {
    using namespace ut;
    using namespace grouping_fixture;
    using atlas::col;

    "group_by() accepts columns and repeated calls add to it"_test = [] {
        const auto once = atlas::select(&Player::level, atlas::count())
                              .from<Player>()
                              .group_by(&Player::level, col(&Player::grade))
                              .to_sql(schema);
        expect(once == R"(SELECT p."level", COUNT(*) FROM "players" p GROUP BY p."level", p."grade")") << once;

        const auto repeated = atlas::select(&Player::level, atlas::count())
                                  .from<Player>()
                                  .group_by(&Player::level)
                                  .group_by(col(&Player::grade))
                                  .to_sql(schema);
        expect(repeated == once) << repeated;
    };

    "clauses and parameters keep SQL order whatever the call order"_test = [] {
        const auto command = atlas::select(atlas::all<Player>(), atlas::count(&Match::id))
                                 .from<Player>()
                                 .group_by(&Player::id)
                                 .having(atlas::count(&Match::id) >= 5)
                                 .order_by(atlas::count(&Match::id).desc())
                                 .order_by(&Player::name)
                                 .limit(10)
                                 .where(col(&Player::name) != "x")
                                 .inner_join<Match>(col(&Match::player_id) == col(&Player::id) && col(&Match::id) > 1)
                                 .to_command(schema);
        expect(command.has_value() >> fatal);
        expect(command->sql == R"(SELECT p."id", p."name", p."level", p."grade", p."ratio", p."rank", COUNT(m."id") )"
                               R"(FROM "players" p )"
                               R"(INNER JOIN "matches" m ON (m."player_id" = p."id" AND m."id" > $1) )"
                               R"(WHERE p."name" != $2 GROUP BY p."id" HAVING COUNT(m."id") >= $3 )"
                               R"(ORDER BY COUNT(m."id") DESC, p."name" ASC LIMIT $4)")
            << command->sql;
        expect(command->parameters == atlas::sql_parameters{"1", "x", "5", "10"});
    };

    "having() combines predicates on aggregates and columns"_test = [] {
        const auto command = levels()
                                 .having(atlas::count() > 1 || !(atlas::max(&Player::name) == "z"))
                                 .having(col(&Player::level) < 9)
                                 .to_command(schema);
        expect(command.has_value() >> fatal);
        expect(command->sql == R"(SELECT p."level" FROM "players" p GROUP BY p."level" )"
                               R"(HAVING ((COUNT(*) > $1 OR NOT (MAX(p."name") = $2)) AND p."level" < $3))")
            << command->sql;
        expect(command->parameters == atlas::sql_parameters{"1", "z", "9"});
    };

    "every comparison operator renders"_test = [] {
        const auto having = [](auto predicate) {
            const auto sql = levels().having(std::move(predicate)).to_sql(schema);
            return sql.substr(sql.find("HAVING ") + 7);
        };
        expect(having(atlas::sum(&Player::level) == 1) == R"(SUM(p."level") = $1)");
        expect(having(atlas::sum(&Player::level) != 1) == R"(SUM(p."level") != $1)");
        expect(having(atlas::avg(&Player::level) < 1) == R"(AVG(p."level") < $1)");
        expect(having(atlas::avg(&Player::level) <= 1) == R"(AVG(p."level") <= $1)");
        expect(having(atlas::min(&Player::level) > 1) == R"(MIN(p."level") > $1)");
        expect(having(atlas::max(&Player::level) >= 1) == R"(MAX(p."level") >= $1)");
        expect(having(atlas::count() == 1) == "COUNT(*) = $1");
        expect(having(atlas::max(&Player::level) > col(&Player::level)) == R"(MAX(p."level") > p."level")");
    };

    "a value is compared as the aggregate's result type"_test = [] {
        const auto parameters = [](auto predicate) { return levels().having(std::move(predicate)).params(schema); };
        constexpr auto beyond_level = std::int32_t{std::numeric_limits<std::int16_t>::max()} + 1;
        constexpr auto beyond_bigint = std::numeric_limits<std::uint64_t>::max();

        // SUM of a smallint is a bigint, and MAX of one is a smallint.
        const auto sum = parameters(atlas::sum(&Player::level) > beyond_level);
        expect(sum.has_value() >> fatal);
        expect(*sum == atlas::sql_parameters{"32768"});
        const auto max = parameters(atlas::max(&Player::level) > beyond_level);
        expect(!max.has_value() >> fatal);
        expect(max.error().code == atlas::pg::errc::invalid_argument);
        const auto count = parameters(atlas::count() > beyond_bigint);
        expect(!count.has_value() >> fatal);
        expect(count.error().code == atlas::pg::errc::invalid_argument);

        // AVG of an integer has decimals, and MIN of a nullable column compares its value.
        const auto avg = parameters(atlas::avg(&Player::level) > 2.5);
        expect(avg.has_value() >> fatal);
        expect(*avg == atlas::sql_parameters{"2.5"});
        const auto min = parameters(atlas::min(&Player::rank) == 3);
        expect(min.has_value() >> fatal);
        expect(*min == atlas::sql_parameters{"3"});
    };

    "order_by() accepts an aggregate"_test = [] {
        const auto sql = levels()
                             .order_by(atlas::count())
                             .order_by(atlas::sum(&Player::level), false)
                             .order_by(atlas::avg(&Player::level).asc())
                             .order_by(atlas::min(&Player::level).desc())
                             .order_by(atlas::max(&Player::level).asc())
                             .order_by(atlas::count().desc())
                             .to_sql(schema);
        expect(sql == R"(SELECT p."level" FROM "players" p GROUP BY p."level" ORDER BY COUNT(*) ASC, )"
                      R"(SUM(p."level") DESC, AVG(p."level") ASC, MIN(p."level") DESC, MAX(p."level") ASC, )"
                      R"(COUNT(*) DESC)")
            << sql;
    };

    "grouping names tagged instances by their alias"_test = [] {
        const auto sql = atlas::select(atlas::count(&Player::id))
                             .from<Player>()
                             .inner_join<Player, rival>(col<rival>(&Player::level) == col(&Player::level))
                             .group_by(col<rival>(&Player::id))
                             .having(atlas::max(col<rival>(&Player::level)) > 1)
                             .order_by(atlas::sum(col<rival>(&Player::level)).desc())
                             .to_sql(schema);
        expect(sql == R"(SELECT COUNT(p."id") FROM "players" p INNER JOIN "players" r ON r."level" = p."level" )"
                      R"(GROUP BY r."id" HAVING MAX(r."level") > $1 ORDER BY SUM(r."level") DESC)")
            << sql;
    };

    "a parameter in having() counts as a comparison"_test = [] {
        const auto reusable = [](const auto &query) { return atlas::detail::returns_compared_columns(query); };
        const auto grouped = [](auto... selected) {
            return atlas::select(selected...).template from<Player>().group_by(&Player::level);
        };

        expect(reusable(grouped(&Player::level)));
        expect(!reusable(grouped(&Player::level).having(atlas::count() > 1)));
        expect(reusable(grouped(&Player::level, atlas::count()).having(atlas::count() > 1)));
        expect(!reusable(grouped(atlas::count()).having(atlas::count(&Player::id) > 1)));

        // The same function over another column, and another function over the same column.
        expect(reusable(grouped(atlas::sum(&Player::level)).having(atlas::sum(&Player::level) > 1)));
        expect(!reusable(grouped(atlas::sum(&Player::grade)).having(atlas::sum(&Player::level) > 1)));
        expect(!reusable(grouped(atlas::max(&Player::level)).having(atlas::min(&Player::level) > 1)));
        expect(!reusable(grouped(atlas::sum(&Player::level)).having(atlas::sum(col<rival>(&Player::level)) > 1)));

        // A column and an aggregate over it do not stand in for each other.
        expect(!reusable(grouped(&Player::level).having(atlas::max(&Player::level) > 1)));
        expect(!reusable(grouped(atlas::max(&Player::level)).having(col(&Player::level) > 1)));
        expect(!reusable(grouped(atlas::all<Player>()).having(atlas::max(&Player::level) > 1)));
        expect(reusable(grouped(&Player::level).having(col(&Player::level) > 1)));

        // where() and having() both count, and comparing two columns sends no parameter.
        expect(!reusable(grouped(atlas::count()).having(atlas::count() > 1).where(col(&Player::level) == 1)));
        expect(reusable(grouped(atlas::count()).having(atlas::max(&Player::level) > col(&Player::level))));
    };
};
