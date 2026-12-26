// Timestamps as PostgreSQL sends them, which depends on the time zone of the
// connection (SPEC-0013, rule 8).

#include <boost/ut.hpp>

#include "../../async/async_test_support.hpp"
#include "atlas/atlas.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/io_context.hpp>

#include <chrono>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace ut = boost::ut;
namespace asio = boost::asio;

namespace timestamps_fixture {

struct Event {
    std::int32_t id{};
    std::chrono::system_clock::time_point happened_at{};
};

constexpr auto atlas_mapping(Event *) {
    return atlas::make_table<Event>("atlas_timestamp_events",
                                    atlas::make_column("id", &Event::id, atlas::primary_key()),
                                    atlas::make_column("happened_at", &Event::happened_at));
}

} // namespace timestamps_fixture

ut::suite<"runtime/timestamps"> timestamps_suite = [] {
    using namespace ut;
    using namespace timestamps_fixture;

    const auto connection = atlas_test::conninfo();
    if (!connection) {
        skip / "requires a live server via ATLAS_TEST_CONNINFO"_test = [] {};
        return;
    }

    "a date from before standard time is read with the seconds of its offset"_test = [&connection] {
        using namespace std::chrono;
        asio::io_context context;
        // One connection, so that every statement runs in the time zone set below.
        atlas::pool pool{context.get_executor(), atlas::pool_config{.url = *connection, .max_size = 1}};
        atlas::database database{pool};
        atlas::session session{database};

        const auto completed = atlas_test::run_on(context, [&]() -> asio::awaitable<bool> {
            constexpr std::span<const char *const> no_parameters{};
            const std::string statements[] = {
                "SET TIME ZONE 'America/Sao_Paulo'",
                "DROP TABLE IF EXISTS atlas_timestamp_events",
                atlas::create_table_sql(atlas::mapping_of<Event>()),
                "INSERT INTO atlas_timestamp_events VALUES (1, '1900-01-01 00:00:00')",
            };
            for (const auto &statement : statements) {
                expect((co_await pool.execute(statement, no_parameters)).has_value() >> fatal) << statement;
            }

            const auto sent = co_await pool.execute("SELECT happened_at FROM atlas_timestamp_events", no_parameters);
            expect(sent.has_value() >> fatal);
            expect(sent->get(0, 0) == "1900-01-01 00:00:00-03:06:28");

            const auto event = co_await session.get<Event>(1);
            expect(event.has_value() >> fatal);
            expect(event->happened_at == sys_days{year{1900} / January / day{1}} + 3h + 6min + 28s);
            co_return true;
        }());
        expect(completed);
    };

    "a timestamp that cannot be read names the DateStyle only when it is the cause"_test = [&connection] {
        asio::io_context context;
        // One connection, so that every statement runs with the DateStyle set below.
        atlas::pool pool{context.get_executor(), atlas::pool_config{.url = *connection, .max_size = 1}};
        atlas::database database{pool};
        atlas::session session{database};

        const auto completed = atlas_test::run_on(context, [&]() -> asio::awaitable<bool> {
            constexpr std::span<const char *const> no_parameters{};
            const auto run_all = [&](std::vector<std::string> statements) -> asio::awaitable<void> {
                for (const auto &statement : statements) {
                    expect((co_await pool.execute(statement, no_parameters)).has_value() >> fatal) << statement;
                }
            };
            co_await run_all({"DROP TABLE IF EXISTS atlas_timestamp_events",
                              atlas::create_table_sql(atlas::mapping_of<Event>()),
                              "INSERT INTO atlas_timestamp_events VALUES (1, '2024-03-15 12:00:00+00'), (2, 'infinity')"});

            const auto infinite = co_await session.get<Event>(2);
            expect(!infinite.has_value() >> fatal);
            expect(infinite.error().message.contains("infinite")) << infinite.error().message;
            expect(!infinite.error().message.contains("DateStyle")) << infinite.error().message;

            co_await run_all({"SET DateStyle = 'German'"});
            const auto entity = co_await session.get<Event>(1);
            expect(!entity.has_value() >> fatal);
            expect(entity.error().code == atlas::pg::errc::decoding_failure);
            expect(entity.error().message.contains("German")) << entity.error().message;

            const auto column = co_await session.select(&Event::happened_at).where(atlas::col(&Event::id) == 1).all();
            expect(!column.has_value() >> fatal);
            expect(column.error().message.contains("German")) << column.error().message;

            co_await run_all({"SET DateStyle = 'ISO'"});
            expect((co_await session.get<Event>(1)).has_value());
            co_return true;
        }());
        expect(completed);
    };
};
