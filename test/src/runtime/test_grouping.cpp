#include <boost/ut.hpp>

#include "../../async/async_test_support.hpp"
#include "atlas/atlas.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/io_context.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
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

namespace runtime_grouping_fixture {

struct Writer {
    std::int64_t id{};
    std::string name{};

    auto operator==(const Writer &) const -> bool = default;
};

constexpr auto atlas_mapping(Writer *) {
    return atlas::make_table<Writer>("atlas_phase3_writers",
                                     atlas::make_column("id", &Writer::id, atlas::primary_key()),
                                     atlas::make_column("name", &Writer::name));
}

struct Story {
    std::int64_t id{};
    std::int64_t writer_id{};
    std::string title{};
    double weight{};

    auto operator==(const Story &) const -> bool = default;
};

constexpr auto atlas_mapping(Story *) {
    return atlas::make_table<Story>("atlas_phase3_stories", atlas::make_column("id", &Story::id, atlas::primary_key()),
                                    atlas::make_column("writer_id", &Story::writer_id),
                                    atlas::make_column("title", &Story::title),
                                    atlas::make_column("weight", &Story::weight));
}

[[nodiscard]] constexpr auto by_writer() {
    return atlas::col(&Story::writer_id) == atlas::col(&Writer::id);
}

template <typename Handle>
consteval void check_terminals() {
    using query = decltype(std::declval<Handle &>()
                               .select(atlas::all<Writer>(), atlas::count(&Story::id))
                               .template from<Writer>()
                               .template inner_join<Story>(by_writer())
                               .group_by(&Writer::id)
                               .having(atlas::count(&Story::id) >= 5)
                               .order_by(atlas::count(&Story::id).desc()));
    using row = std::tuple<Writer, std::int64_t>;
    static_assert(std::is_same_v<decltype(std::declval<query>().all()), atlas::pg_awaitable<std::vector<row>>>);
    static_assert(std::is_same_v<decltype(std::declval<query>().first()), atlas::pg_awaitable<std::optional<row>>>);
    static_assert(std::is_same_v<decltype(std::declval<query>().one()), atlas::pg_awaitable<row>>);
}

[[nodiscard]] auto run_sql(atlas::pool &pool, std::string sql) -> asio::awaitable<bool> {
    auto result = co_await pool.execute(sql, std::span<const char *const>{});
    co_return result.has_value();
}

const Writer ana{1, "Ana"};
const Writer bia{2, "Bia"};

// Recreates the tables and runs `body(session, pool)`. Ana wrote three stories,
// Bia one and Caio none.
template <typename Body>
[[nodiscard]] auto run_seeded(const std::string &connection, Body body, std::size_t pool_size = 2) -> bool {
    asio::io_context context;
    atlas::pool_config configuration;
    configuration.url = connection;
    configuration.max_size = pool_size;
    configuration.timeout = 5s;
    atlas::pool pool{context.get_executor(), configuration};
    atlas::database database{pool};
    atlas::session session{database};

    return atlas_test::run_on(context, [&]() -> asio::awaitable<bool> {
        for (std::string sql :
             {std::string{"DROP TABLE IF EXISTS atlas_phase3_writers"},
              std::string{"DROP TABLE IF EXISTS atlas_phase3_stories"},
              atlas::create_table_sql(atlas::mapping_of<Writer>()), atlas::create_table_sql(atlas::mapping_of<Story>()),
              std::string{"INSERT INTO atlas_phase3_writers VALUES (1, 'Ana'), (2, 'Bia'), (3, 'Caio')"},
              std::string{"INSERT INTO atlas_phase3_stories VALUES (10, 1, 'One', 0.5), (11, 1, 'Two', 0.1), "
                          "(12, 1, 'Three', 2), (13, 2, 'Four', 4)"}}) {
            if (!(co_await run_sql(pool, std::move(sql)))) {
                co_return false;
            }
        }
        co_await body(session, pool);
        co_return true;
    }());
}

// Runs `check(handle)` on the session, then on a transaction.
template <typename Check>
[[nodiscard]] auto run_on_both_handles(const std::string &connection, Check check) -> bool {
    return run_seeded(connection, [check](atlas::session &db, atlas::pool &) -> asio::awaitable<void> {
        using namespace ut;
        co_await check(db);
        auto transaction = co_await db.transaction();
        ut::expect(transaction.has_value() >> fatal);
        co_await check(*transaction);
        auto committed = co_await transaction->commit();
        ut::expect(committed.has_value());
    });
}

} // namespace runtime_grouping_fixture

ut::suite<"runtime/grouping"> runtime_grouping_suite = [] {
    using namespace ut;
    using namespace runtime_grouping_fixture;

    "terminals return the grouped shape"_test = [] {
        check_terminals<atlas::session>();
        check_terminals<atlas::session_transaction>();
        expect(true);
    };
};

ut::suite<"runtime/grouping/integration"> runtime_grouping_integration_suite = [] {
    using namespace ut;
    using namespace runtime_grouping_fixture;
    using atlas::col;
    namespace pg = atlas::pg;

    const auto connection = atlas_test::conninfo();
    if (!connection) {
        skip / "requires a live server via ATLAS_TEST_CONNINFO"_test = [] {};
        return;
    }

    "groups return columns, entities and aggregates"_test = [&connection] {
        const auto check = [](auto &db) -> asio::awaitable<void> {
            using row = std::tuple<std::string, Writer, std::int64_t, std::optional<double>>;
            const auto writers_with = [&db](int stories) {
                return db
                    .select(&Writer::name, atlas::all<Writer>(), atlas::count(&Story::id), atlas::sum(&Story::weight))
                    .template from<Writer>()
                    .template inner_join<Story>(by_writer())
                    .where(col(&Story::title) != "Two")
                    .group_by(&Writer::id)
                    .having(atlas::count(&Story::id) >= stories)
                    .order_by(atlas::count(&Story::id).desc());
            };
            const row of_ana{"Ana", ana, 2, 2.5};
            const row of_bia{"Bia", bia, 1, 4.0};

            // The three run the same kept statement with another value.
            auto several = co_await writers_with(1).all();
            expect(several.has_value() >> fatal);
            expect(*several == std::vector<row>{of_ana, of_bia});
            auto one = co_await writers_with(2).one();
            expect(one.has_value() >> fatal);
            expect(*one == of_ana);
            auto none = co_await writers_with(3).all();
            expect(none.has_value() >> fatal);
            expect(none->empty());

            auto first = co_await writers_with(1).first();
            expect(first.has_value() >> fatal);
            expect(*first == std::optional<row>{of_ana});
            auto no_first = co_await writers_with(3).first();
            expect(no_first.has_value() >> fatal);
            expect(!no_first->has_value());
            auto no_one = co_await writers_with(3).one();
            expect(!no_one.has_value() >> fatal);
            expect(no_one.error().code == pg::errc::not_found);
        };
        expect(run_on_both_handles(*connection, check));
    };

    "groups are compared and ordered by every aggregate"_test = [&connection] {
        const auto check = [](auto &db) -> asio::awaitable<void> {
            const auto writers = [&db](auto predicate, auto order) {
                return db.select(&Story::writer_id)
                    .group_by(&Story::writer_id)
                    .having(std::move(predicate))
                    .order_by(order)
                    .all();
            };
            const auto returns = [](const auto &rows, std::vector<std::int64_t> expected) {
                return rows.has_value() && *rows == expected;
            };

            expect(returns(co_await writers(atlas::count() > 0, atlas::count().asc()), {2, 1}));
            expect(returns(co_await writers(atlas::sum(&Story::weight) < 3, atlas::sum(&Story::weight).asc()), {1}));
            expect(returns(co_await writers(atlas::avg(&Story::id) == 11, atlas::avg(&Story::id).asc()), {1}));
            expect(returns(co_await writers(atlas::avg(&Story::id) != 11.5, atlas::avg(&Story::id).desc()), {2, 1}));
            expect(
                returns(co_await writers(atlas::min(&Story::title) <= "One", atlas::min(&Story::title).asc()), {2, 1}));
            expect(returns(co_await writers(atlas::max(&Story::title) >= "Two", atlas::max(&Story::title).asc()), {1}));
        };
        expect(run_on_both_handles(*connection, check));
    };

    "a left join groups the rows without a match"_test = [&connection] {
        const auto check = [](auto &db) -> asio::awaitable<void> {
            auto totals = co_await db.select(&Writer::name, atlas::count(&Story::id), atlas::max(&Story::weight))
                              .template from<Writer>()
                              .template left_join<Story>(by_writer())
                              .group_by(&Writer::id)
                              .order_by(atlas::count(&Story::id))
                              .all();
            expect(totals.has_value() >> fatal);
            expect(*totals == std::vector<std::tuple<std::string, std::int64_t, std::optional<double>>>{
                                  {"Caio", 0, std::nullopt}, {"Bia", 1, 4.0}, {"Ana", 3, 2.0}});
        };
        expect(run_on_both_handles(*connection, check));
    };

    "an ungrouped column is a grouping error"_test = [&connection] {
        const auto body = [](atlas::session &db, atlas::pool &) -> asio::awaitable<void> {
            const auto ungrouped = [](auto &handle) {
                return handle.select(&Writer::name, atlas::count())
                    .group_by(&Writer::name)
                    .having(col(&Writer::id) > 0);
            };
            auto on_session = co_await ungrouped(db).all();
            expect(!on_session.has_value() >> fatal);
            expect(on_session.error().code == pg::errc::grouping_error);
            expect(on_session.error().sqlstate == "42803");

            auto selected = co_await db.select(&Story::title, atlas::count()).group_by(&Story::writer_id).all();
            expect(!selected.has_value() >> fatal);
            expect(selected.error().code == pg::errc::grouping_error);

            auto transaction = co_await db.transaction();
            expect(transaction.has_value() >> fatal);
            auto in_transaction = co_await ungrouped(*transaction).all();
            expect(!in_transaction.has_value() >> fatal);
            expect(in_transaction.error().code == pg::errc::grouping_error);
            auto rolled_back = co_await transaction->rollback();
            expect(rolled_back.has_value() >> fatal);

            auto after = co_await db.select(atlas::count()).from<Writer>().one();
            expect(after.has_value() >> fatal);
            expect(*after == 3_ll);
        };
        expect(run_seeded(*connection, body));
    };

    // One connection, so that a kept statement would be used again.
    "a having() parameter follows a column that changes type"_test = [&connection] {
        const auto body = [](atlas::session &db, atlas::pool &pool) -> asio::awaitable<void> {
            const auto find = [&db] {
                return db.select(&Story::title).group_by(&Story::id).having(atlas::sum(&Story::weight) == 0.1).all();
            };
            const std::vector<std::string> expected{"Two"};

            expect(co_await run_sql(pool, "ALTER TABLE atlas_phase3_stories ALTER COLUMN weight TYPE real"));
            auto before = co_await find();
            expect(before.has_value() >> fatal);
            expect(*before == expected);

            expect(
                co_await run_sql(pool, "ALTER TABLE atlas_phase3_stories ALTER COLUMN weight TYPE double precision"));
            expect(co_await run_sql(pool, "UPDATE atlas_phase3_stories SET weight = 0.1 WHERE id = 11"));
            auto after = co_await find();
            expect(after.has_value() >> fatal);
            expect(*after == expected);
        };
        expect(run_seeded(*connection, body, 1));
    };
};
