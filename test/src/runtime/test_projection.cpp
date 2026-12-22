#include <boost/ut.hpp>

#include "atlas/atlas.hpp"
#include "../../async/async_test_support.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/io_context.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace ut = boost::ut;
namespace asio = boost::asio;
using namespace std::chrono_literals;

namespace runtime_projection_fixture {

struct Score {
    std::int64_t id{};
    std::string name{};
    std::int16_t level{};
    std::int64_t points{};
    double weight{};
    bool active{};
    std::optional<std::int32_t> rank{};
    std::int32_t cached{}; // not mapped
};

constexpr auto atlas_mapping(Score *) {
    return atlas::make_table<Score>(
        "atlas_phase3_scores", atlas::make_column("id", &Score::id, atlas::primary_key(), atlas::generated()),
        atlas::make_column("name", &Score::name), atlas::make_column("level", &Score::level),
        atlas::make_column("points", &Score::points), atlas::make_column("weight", &Score::weight),
        atlas::make_column("active", &Score::active), atlas::make_column("rank", &Score::rank));
}

// Reads the text column of the same table as an integer, so a row whose name is
// not a number cannot be decoded.
struct NumberedScore {
    std::int64_t id{};
    std::int32_t name{};
};

constexpr auto atlas_mapping(NumberedScore *) {
    return atlas::make_table<NumberedScore>(
        "atlas_phase3_scores", atlas::make_column("id", &NumberedScore::id, atlas::primary_key(), atlas::generated()),
        atlas::make_column("name", &NumberedScore::name));
}

[[nodiscard]] auto pool_configuration(std::string url, std::size_t size) -> atlas::pool_config {
    atlas::pool_config configuration;
    configuration.url = std::move(url);
    configuration.max_size = size;
    configuration.timeout = 5s;
    return configuration;
}

// Runs SQL that returns nothing the test looks at.
[[nodiscard]] auto run_sql(atlas::pool &pool, std::string sql) -> asio::awaitable<bool> {
    auto result = co_await pool.execute(sql, std::span<const char *const>{});
    co_return result.has_value();
}

[[nodiscard]] auto default_scores() -> std::vector<Score> {
    return {{.name = "Ana", .level = 1, .points = 10, .weight = 0.5, .active = true, .rank = 7},
            {.name = "Bia", .level = 2, .points = 20, .weight = 1.5, .active = false, .rank = std::nullopt},
            {.name = "Caio", .level = 2, .points = 30, .weight = 2.5, .active = true, .rank = 9}};
}

// Recreates the table from the mapping's DDL, fills it with `scores` and runs
// `body(session, pool)`.
template<typename Body>
[[nodiscard]] auto run_seeded(const std::string &connection, std::vector<Score> scores, Body body, std::size_t pool_size = 2)
    -> bool {
    asio::io_context context;
    atlas::pool pool{context.get_executor(), pool_configuration(connection, pool_size)};
    atlas::database database{pool};
    atlas::session session{database};

    return atlas_test::run_on(context, [&]() -> asio::awaitable<bool> {
        if (!(co_await run_sql(pool, "DROP TABLE IF EXISTS atlas_phase3_scores")) ||
            !(co_await run_sql(pool, atlas::create_table_sql(atlas::mapping_of<Score>())))) {
            co_return false;
        }
        for (const auto &score : scores) {
            auto inserted = co_await session.insert(score);
            if (!inserted) {
                co_return false;
            }
        }
        co_await body(session, pool);
        co_return true;
    }());
}

// Runs `check(handle)` on the session, then on a transaction.
template<typename Check>
[[nodiscard]] auto on_both_handles(atlas::session &db, Check check) -> asio::awaitable<void> {
    co_await check(db);
    using namespace ut;
    auto transaction = co_await db.transaction();
    ut::expect(transaction.has_value() >> fatal);
    co_await check(*transaction);
    auto committed = co_await transaction->commit();
    ut::expect(committed.has_value());
}

// Stands in for a session: keeps the command each terminal asks it to run.
struct recording_owner {
    std::string sql;
    atlas::sql_parameters parameters;
    std::optional<atlas::detail::statement_reuse> reuse;

    template<typename... Expressions>
    auto select(Expressions &&...expressions) {
        return atlas::detail::start_select(*this, std::forward<Expressions>(expressions)...);
    }

    auto run(std::expected<atlas::sql_command, atlas::pg::error> command, atlas::detail::statement_reuse requested)
        -> atlas::pg_awaitable<atlas::pg::result> {
        sql = command ? command->sql : command.error().message;
        parameters = command ? command->parameters : atlas::sql_parameters{};
        reuse = requested;
        return never_awaited();
    }

private:
    static auto never_awaited() -> atlas::pg_awaitable<atlas::pg::result> {
        co_return std::unexpected(atlas::pg::error{"not awaited", atlas::pg::errc::invalid_state});
    }
};

template<typename Handle>
consteval void check_terminals() {
    using std::is_same_v;
    using name_and_id = std::tuple<std::string, std::int64_t>;

    using name = decltype(std::declval<Handle &>().select(&Score::name));
    static_assert(is_same_v<decltype(std::declval<name>().all()), atlas::pg_awaitable<std::vector<std::string>>>);
    static_assert(is_same_v<decltype(std::declval<name>().first()), atlas::pg_awaitable<std::optional<std::string>>>);
    static_assert(is_same_v<decltype(std::declval<name>().one()), atlas::pg_awaitable<std::string>>);

    using pair = decltype(std::declval<Handle &>().select(&Score::name, &Score::id));
    static_assert(is_same_v<decltype(std::declval<pair>().all()), atlas::pg_awaitable<std::vector<name_and_id>>>);
    static_assert(is_same_v<decltype(std::declval<pair>().first()), atlas::pg_awaitable<std::optional<name_and_id>>>);
    static_assert(is_same_v<decltype(std::declval<pair>().one()), atlas::pg_awaitable<name_and_id>>);

    using rank = decltype(std::declval<Handle &>().select(&Score::rank));
    static_assert(is_same_v<decltype(std::declval<rank>().first()),
                            atlas::pg_awaitable<std::optional<std::optional<std::int32_t>>>>);
}

} // namespace runtime_projection_fixture

ut::suite<"runtime/projection"> runtime_projection_suite = [] {
    using namespace ut;
    using atlas::col;
    using atlas::detail::statement_reuse;
    using runtime_projection_fixture::recording_owner;
    using runtime_projection_fixture::Score;

    "terminals return the selected shape"_test = [] {
        runtime_projection_fixture::check_terminals<atlas::session>();
        runtime_projection_fixture::check_terminals<atlas::session_transaction>();
        expect(true);
    };

    "expressions render in the order they are given"_test = [] {
        recording_owner owner;

        (void)owner.select(&Score::name, &Score::id)
            .where(col(&Score::id) > 3)
            .order_by(&Score::name)
            .limit(2)
            .all();
        expect(owner.sql ==
               R"(SELECT a."name", a."id" FROM "atlas_phase3_scores" a WHERE a."id" > $1 ORDER BY a."name" ASC LIMIT $2)")
            << owner.sql;
        expect(owner.parameters == atlas::sql_parameters{"3", "2"});

        (void)owner.select(atlas::count()).from<Score>().one();
        expect(owner.sql == R"(SELECT COUNT(*) FROM "atlas_phase3_scores" a LIMIT $1)") << owner.sql;
        expect(owner.parameters == atlas::sql_parameters{"2"});
    };

    "a filter on a column that is not returned is not prepared"_test = [] {
        recording_owner owner;

        (void)owner.select(&Score::name).where(col(&Score::level) == 1).all();
        expect(owner.reuse == statement_reuse::never);
        (void)owner.select(&Score::level).where(col(&Score::level) == 1).all();
        expect(owner.reuse == statement_reuse::cached);
        (void)owner.select(atlas::all<Score>()).where(col(&Score::level) == 1).all();
        expect(owner.reuse == statement_reuse::cached);
    };
};

ut::suite<"runtime/projection/integration"> runtime_projection_integration_suite = [] {
    using namespace ut;
    using atlas::col;
    using namespace runtime_projection_fixture;
    namespace pg = atlas::pg;

    const auto connection = atlas_test::conninfo();
    if (!connection) {
        skip / "requires a live server via ATLAS_TEST_CONNINFO"_test = [] {};
        return;
    }

    "columns come back as values and tuples"_test = [&connection] {
        const auto check = [](auto &db) -> asio::awaitable<void> {
            auto names = co_await db.select(&Score::name).order_by(&Score::name).all();
            expect(names.has_value() >> fatal);
            expect(*names == std::vector<std::string>{"Ana", "Bia", "Caio"});

            using name_and_rank = std::tuple<std::string, std::optional<std::int32_t>>;
            auto pairs = co_await db.select(&Score::name, &Score::rank).order_by(&Score::name).all();
            expect(pairs.has_value() >> fatal);
            expect(*pairs == std::vector<name_and_rank>{{"Ana", 7}, {"Bia", std::nullopt}, {"Caio", 9}});

            auto single = co_await db.select(&Score::name, &Score::level).where(col(&Score::level) == 1).all();
            expect(single.has_value() >> fatal);
            expect(single->size() == 1_u);

            auto nobody = co_await db.select(&Score::name).where(col(&Score::level) > 99).all();
            expect(nobody.has_value() >> fatal);
            expect(nobody->empty());

            auto last = co_await db.select(&Score::name).order_by(&Score::name, false).first();
            expect(last.has_value() >> fatal);
            expect(*last == std::optional<std::string>{"Caio"});

            auto none = co_await db.select(&Score::name).where(col(&Score::level) > 99).first();
            expect(none.has_value() >> fatal);
            expect(!none->has_value());

            auto ana = co_await db.select(&Score::name).where(col(&Score::level) == 1).one();
            expect(ana.has_value() >> fatal);
            expect(*ana == "Ana");

            auto missing = co_await db.select(&Score::name).where(col(&Score::level) > 99).one();
            expect(!missing.has_value() >> fatal);
            expect(missing.error().code == pg::errc::not_found);

            auto several = co_await db.select(&Score::name).where(col(&Score::level) == 2).one();
            expect(!several.has_value() >> fatal);
            expect(several.error().code == pg::errc::multiple_rows);

            auto whole = co_await db.select(atlas::all<Score>()).where(col(&Score::level) == 1).one();
            expect(whole.has_value() >> fatal);
            expect(whole->name == "Ana");
        };
        expect(run_seeded(*connection, default_scores(), [check](atlas::session &db, atlas::pool &) -> asio::awaitable<void> {
            co_await on_both_handles(db, check);
        }));
    };

    "totals cover the filtered rows"_test = [&connection] {
        const auto check = [](auto &db) -> asio::awaitable<void> {
            auto totals = co_await db
                              .select(atlas::count(), atlas::count(&Score::rank), atlas::min(&Score::name),
                                      atlas::max(&Score::level), atlas::sum(&Score::points), atlas::sum(&Score::weight),
                                      atlas::avg(&Score::level))
                              .where(col(&Score::name) != "Caio")
                              .one();
            expect(totals.has_value() >> fatal);
            const auto &[rows, ranked, first_name, top_level, points, weight, average] = *totals;
            expect(rows == 2_ll);
            expect(ranked == 1_ll);
            expect(first_name == std::optional<std::string>{"Ana"});
            expect(top_level == std::optional<std::int16_t>{std::int16_t{2}});
            expect(points == std::optional<std::int64_t>{30});
            expect(weight == std::optional<double>{2.0});
            expect(average == std::optional<double>{1.5});

            auto everyone = co_await db.select(atlas::count()).template from<Score>().one();
            expect(everyone.has_value() >> fatal);
            expect(*everyone == 3_ll);
        };
        expect(run_seeded(*connection, default_scores(), [check](atlas::session &db, atlas::pool &) -> asio::awaitable<void> {
            co_await on_both_handles(db, check);
        }));
    };

    "totals over no rows are empty"_test = [&connection] {
        expect(run_seeded(*connection, {}, [](atlas::session &db, atlas::pool &) -> asio::awaitable<void> {
            auto totals = co_await db
                              .select(atlas::count(), atlas::min(&Score::rank), atlas::max(&Score::level),
                                      atlas::sum(&Score::points), atlas::avg(&Score::weight))
                              .one();
            expect(totals.has_value() >> fatal);
            expect(std::get<0>(*totals) == 0_ll);
            expect(!std::get<1>(*totals).has_value());
            expect(!std::get<2>(*totals).has_value());
            expect(!std::get<3>(*totals).has_value());
            expect(!std::get<4>(*totals).has_value());
        }));
    };

    "a sum beyond int64 is a decoding failure"_test = [&connection] {
        static constexpr auto huge = std::numeric_limits<std::int64_t>::max();
        std::vector<Score> scores{{.name = "a", .points = huge}, {.name = "b", .points = huge}};
        expect(run_seeded(*connection, std::move(scores), [](atlas::session &db, atlas::pool &) -> asio::awaitable<void> {
            auto total = co_await db.select(atlas::sum(&Score::points)).one();
            expect(!total.has_value() >> fatal);
            expect(total.error().code == pg::errc::decoding_failure);

            auto largest = co_await db.select(atlas::max(&Score::points)).one();
            expect(largest.has_value() >> fatal);
            expect(*largest == std::optional<std::int64_t>{huge});
        }));
    };

    // One connection, so that a kept statement would be used again.
    "a filter follows a column that changes type"_test = [&connection] {
        const auto body = [](atlas::session &db, atlas::pool &pool) -> asio::awaitable<void> {
            const auto find = [&db] { return db.select(&Score::id).where(col(&Score::weight) == 0.1).one(); };

            expect(co_await run_sql(pool, "ALTER TABLE atlas_phase3_scores ALTER COLUMN weight TYPE real"));
            auto before = co_await find();
            expect(before.has_value() >> fatal);

            expect(co_await run_sql(pool, "ALTER TABLE atlas_phase3_scores ALTER COLUMN weight TYPE double precision"));
            expect(co_await run_sql(pool, "UPDATE atlas_phase3_scores SET weight = 0.1"));
            auto after = co_await find();
            expect(after.has_value() >> fatal);
            expect(*after == *before);
        };
        expect(run_seeded(*connection, {{.name = "Ana", .weight = 0.1}}, body, 1));
    };

    "a missing row is not a NULL value"_test = [&connection] {
        expect(run_seeded(*connection, default_scores(), [](atlas::session &db, atlas::pool &) -> asio::awaitable<void> {
            auto no_row = co_await db.select(&Score::rank).where(col(&Score::name) == "Nobody").first();
            expect(no_row.has_value() >> fatal);
            expect(!no_row->has_value());

            auto null_rank = co_await db.select(&Score::rank).where(col(&Score::name) == "Bia").first();
            expect(null_rank.has_value() >> fatal);
            expect(null_rank->has_value() >> fatal);
            expect(!(*null_rank)->has_value());
        }));
    };

    "one undecodable value fails the whole read"_test = [&connection] {
        std::vector<Score> scores{{.name = "1"}, {.name = "oops"}, {.name = "3"}};
        expect(run_seeded(*connection, std::move(scores), [](atlas::session &db, atlas::pool &) -> asio::awaitable<void> {
            auto rows = co_await db.select(&NumberedScore::id, &NumberedScore::name).order_by(&NumberedScore::id).all();
            expect(!rows.has_value() >> fatal);
            expect(rows.error().code == pg::errc::decoding_failure);
        }));
    };

    "a bool column fills a vector"_test = [&connection] {
        expect(run_seeded(*connection, default_scores(), [](atlas::session &db, atlas::pool &) -> asio::awaitable<void> {
            auto flags = co_await db.select(&Score::active).order_by(&Score::id).all();
            expect(flags.has_value() >> fatal);
            expect(*flags == std::vector<bool>{true, false, true});
        }));
    };

    "an unmapped member leaves the session usable"_test = [&connection] {
        expect(run_seeded(*connection, default_scores(), [](atlas::session &db, atlas::pool &) -> asio::awaitable<void> {
            auto alone = co_await db.select(&Score::cached).all();
            expect(!alone.has_value() >> fatal);
            expect(alone.error().code == pg::errc::mapping_failure);

            auto aggregated = co_await db.select(atlas::max(&Score::cached)).one();
            expect(!aggregated.has_value() >> fatal);
            expect(aggregated.error().code == pg::errc::mapping_failure);

            auto names = co_await db.select(&Score::name).all();
            expect(names.has_value() >> fatal);
            expect(names->size() == 3_u);
        }));
    };
};
