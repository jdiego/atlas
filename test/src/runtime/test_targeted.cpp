// Covers update<Entity>() and remove<Entity>() on a session and a transaction.
// The statements that must not compile are in test/cmake/invalid-query/execute.cpp.
#include <boost/ut.hpp>

#include "../../async/async_test_support.hpp"
#include "atlas/atlas.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/io_context.hpp>

#include <chrono>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace ut = boost::ut;
namespace asio = boost::asio;
using namespace std::chrono_literals;

namespace targeted_fixture {

struct Task {
    std::int64_t id{};
    std::string title{};
    std::int16_t priority{};
    std::optional<std::string> owner{};
};

constexpr auto atlas_mapping(Task *) {
    return atlas::make_table<Task>(
        "atlas_phase2_targets", atlas::make_column("id", &Task::id, atlas::primary_key(), atlas::generated()),
        atlas::make_column("title", &Task::title), atlas::make_column("priority", &Task::priority),
        atlas::make_column("owner", &Task::owner));
}

// Runs `body(session)` against a table holding a/1/ana, b/2/NULL and c/2/NULL
// (title, priority, owner).
template <typename Body>
[[nodiscard]] auto run_seeded(const std::string &connection, Body body) -> bool {
    asio::io_context context;
    atlas::pool_config configuration;
    configuration.url = connection;
    configuration.max_size = 2;
    configuration.timeout = 5s;
    atlas::pool pool{context.get_executor(), configuration};
    atlas::database database{pool};
    atlas::session session{database};

    return atlas_test::run_on(context, [&]() -> asio::awaitable<bool> {
        constexpr std::span<const char *const> no_parameters{};
        if (!(co_await pool.execute("DROP TABLE IF EXISTS atlas_phase2_targets", no_parameters))) {
            co_return false;
        }
        if (!(co_await pool.execute(atlas::create_table_sql(atlas::mapping_of<Task>()), no_parameters))) {
            co_return false;
        }
        const std::vector<Task> tasks{{0, "a", 1, "ana"}, {0, "b", 2, std::nullopt}, {0, "c", 2, std::nullopt}};
        for (const auto &task : tasks) {
            if (!(co_await session.insert(task))) {
                co_return false;
            }
        }
        co_await body(session);
        co_return true;
    }());
}

// "title/priority/owner" for every row, in title order.
template <typename Session>
[[nodiscard]] auto contents(Session &db) -> asio::awaitable<std::vector<std::string>> {
    std::vector<std::string> rows;
    auto tasks = co_await db.template select<Task>().order_by(&Task::title).all();
    if (!tasks) {
        co_return std::vector<std::string>{tasks.error().message};
    }
    for (const auto &task : *tasks) {
        rows.push_back(task.title + "/" + std::to_string(task.priority) + "/" + task.owner.value_or("-"));
    }
    co_return rows;
}

} // namespace targeted_fixture

ut::suite<"runtime/targeted"> runtime_targeted_suite = [] {
    using namespace ut;
    using targeted_fixture::Task;

    "execute returns the number of affected rows"_test = [] {
        asio::io_context context;
        atlas::pool pool{context.get_executor(), atlas::pool_config{.url = "host=invalid", .max_size = 0}};
        atlas::database database{pool};
        atlas::session session{database};

        static_assert(std::is_same_v<decltype(session.update<Task>().set(&Task::title, "x").all_rows().execute()),
                                     atlas::pg_awaitable<std::uint64_t>>);
        static_assert(
            std::is_same_v<decltype(session.remove<Task>().all_rows().execute()), atlas::pg_awaitable<std::uint64_t>>);
        expect(true);
    };
};

ut::suite<"runtime/targeted/integration"> runtime_targeted_integration_suite = [] {
    using namespace ut;
    using atlas::col;
    using targeted_fixture::contents;
    using targeted_fixture::run_seeded;
    using targeted_fixture::Task;
    using rows = std::vector<std::string>;
    namespace pg = atlas::pg;

    const auto connection = atlas_test::conninfo();
    if (!connection) {
        skip / "requires a live server via ATLAS_TEST_CONNINFO"_test = [] {};
        return;
    }

    "update changes the matching rows and counts them"_test = [&connection] {
        expect(run_seeded(*connection, [](atlas::session &db) -> asio::awaitable<void> {
            auto several = co_await db.update<Task>()
                               .set(&Task::priority, 5)
                               .set(&Task::owner, "bia")
                               .where(col(&Task::priority) == 2)
                               .where(col(&Task::owner).is_null())
                               .execute();
            expect(several.has_value() >> fatal);
            expect(*several == 2_ull);
            expect(co_await contents(db) == rows{"a/1/ana", "b/5/bia", "c/5/bia"});

            auto one =
                co_await db.update<Task>().set(&Task::owner, std::nullopt).where(col(&Task::title) == "a").execute();
            expect(one.has_value() >> fatal);
            expect(*one == 1_ull);

            auto none = co_await db.update<Task>().set(&Task::priority, 9).where(col(&Task::title) == "z").execute();
            expect(none.has_value() >> fatal);
            expect(*none == 0_ull);
            expect(co_await contents(db) == rows{"a/1/-", "b/5/bia", "c/5/bia"});
        }));
    };

    "remove deletes the matching rows and counts them"_test = [&connection] {
        expect(run_seeded(*connection, [](atlas::session &db) -> asio::awaitable<void> {
            auto none = co_await db.remove<Task>().where(col(&Task::title) == "z").execute();
            expect(none.has_value() >> fatal);
            expect(*none == 0_ull);

            auto several = co_await db.remove<Task>().where(col(&Task::priority) == 2).execute();
            expect(several.has_value() >> fatal);
            expect(*several == 2_ull);
            expect(co_await contents(db) == rows{"a/1/ana"});
        }));
    };

    "all_rows reaches the whole table"_test = [&connection] {
        expect(run_seeded(*connection, [](atlas::session &db) -> asio::awaitable<void> {
            auto updated = co_await db.update<Task>().set(&Task::priority, 0).all_rows().execute();
            expect(updated.has_value() >> fatal);
            expect(*updated == 3_ull);
            expect(co_await contents(db) == rows{"a/0/ana", "b/0/-", "c/0/-"});

            auto removed = co_await db.remove<Task>().all_rows().execute();
            expect(removed.has_value() >> fatal);
            expect(*removed == 3_ull);
        }));
    };

    "payloads stay values"_test = [&connection] {
        expect(run_seeded(*connection, [](atlas::session &db) -> asio::awaitable<void> {
            auto removed = co_await db.remove<Task>().where(col(&Task::title) == "x' OR '1'='1").execute();
            expect(removed.has_value() >> fatal);
            expect(*removed == 0_ull);

            auto updated = co_await db.update<Task>()
                               .set(&Task::owner, "x', priority = 99 --")
                               .where(col(&Task::title) == "a")
                               .execute();
            expect(updated.has_value() >> fatal);
            expect(co_await contents(db) == rows{"a/1/x', priority = 99 --", "b/2/-", "c/2/-"});
        }));
    };

    "an empty list removes nothing"_test = [&connection] {
        expect(run_seeded(*connection, [](atlas::session &db) -> asio::awaitable<void> {
            auto removed = co_await db.remove<Task>().where(col(&Task::id).in(std::vector<std::int64_t>{})).execute();
            expect(removed.has_value() >> fatal);
            expect(*removed == 0_ull);
        }));
    };

    "a statement that cannot be rendered changes nothing"_test = [&connection] {
        expect(run_seeded(*connection, [](atlas::session &db) -> asio::awaitable<void> {
            const auto unchanged = rows{"a/1/ana", "b/2/-", "c/2/-"};

            auto overflow = co_await db.update<Task>().set(&Task::priority, 70000).all_rows().execute();
            expect(!overflow.has_value() >> fatal);
            expect(overflow.error().code == pg::errc::invalid_argument);
            expect(co_await contents(db) == unchanged);

            auto generated = co_await db.update<Task>().set(&Task::id, 9).where(col(&Task::title) == "a").execute();
            expect(!generated.has_value() >> fatal);
            expect(generated.error().code == pg::errc::invalid_argument);

            auto filter = co_await db.remove<Task>().where(col(&Task::priority) < 70000).execute();
            expect(!filter.has_value() >> fatal);
            expect(filter.error().code == pg::errc::invalid_argument);
            expect(co_await contents(db) == unchanged);
        }));
    };

    "a stored awaitable outlives its builder"_test = [&connection] {
        expect(run_seeded(*connection, [](atlas::session &db) -> asio::awaitable<void> {
            auto update =
                db.update<Task>().set(&Task::owner, std::string(64, 'x')).where(col(&Task::title) == "a").execute();
            auto remove = db.remove<Task>().where(col(&Task::title) != std::string(64, 'y')).execute();

            auto updated = co_await std::move(update);
            expect(updated.has_value() >> fatal);
            expect(*updated == 1_ull);
            auto removed = co_await std::move(remove);
            expect(removed.has_value() >> fatal);
            expect(*removed == 3_ull);
        }));
    };

    "statements belong to their transaction"_test = [&connection] {
        expect(run_seeded(*connection, [](atlas::session &db) -> asio::awaitable<void> {
            auto transaction = co_await db.transaction();
            expect(transaction.has_value() >> fatal);

            auto updated = co_await transaction->update<Task>().set(&Task::priority, 7).all_rows().execute();
            expect(updated.has_value() >> fatal);
            expect(*updated == 3_ull);
            auto removed = co_await transaction->remove<Task>().where(col(&Task::title) == "a").execute();
            expect(removed.has_value() >> fatal);
            expect(*removed == 1_ull);
            expect(co_await contents(*transaction) == rows{"b/7/-", "c/7/-"});

            auto refused_update = co_await db.update<Task>().set(&Task::priority, 8).all_rows().execute();
            expect(!refused_update.has_value() >> fatal);
            expect(refused_update.error().code == pg::errc::invalid_state);
            auto refused_remove = co_await db.remove<Task>().all_rows().execute();
            expect(!refused_remove.has_value() >> fatal);
            expect(refused_remove.error().code == pg::errc::invalid_state);

            expect((co_await transaction->rollback()).has_value());
            expect(co_await contents(db) == rows{"a/1/ana", "b/2/-", "c/2/-"});
        }));
    };
};
