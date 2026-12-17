// Covers execute_prepared() against a live server. What is prepared is read back
// from pg_prepared_statements, which does not list unnamed statements.
#include <boost/ut.hpp>

#include "async_test_support.hpp"
#include "atlas/async/async_engine.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/this_coro.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <expected>
#include <initializer_list>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace ut = boost::ut;
namespace asio = boost::asio;
using namespace std::chrono_literals;

namespace {

using atlas::pg::errc;

constexpr std::span<const char *const> no_params{};

// Runs `body(connection)` on a connection that caches up to `capacity` statements.
template <typename Body>
[[nodiscard]] auto run_connected(const std::string &url, std::size_t capacity, Body body) -> bool {
    asio::io_context context;
    return atlas_test::run_on(context, [&]() -> asio::awaitable<bool> {
        auto connection = co_await atlas::async_connection::connect(context.get_executor(), url,
                                                                    atlas::default_cleanup_budget, capacity);
        if (!connection) {
            co_return false;
        }
        co_await body(*connection);
        co_return true;
    }());
}

// The first field of the only row, or the error message.
template <typename Connection>
[[nodiscard]] auto scalar(Connection &connection, std::string_view sql) -> asio::awaitable<std::string> {
    auto result = co_await connection.execute(sql, no_params);
    if (!result) {
        co_return result.error().message;
    }
    co_return std::string{result->get(0, 0).value_or(std::nullopt).value_or("NULL")};
}

// The SQL of every prepared statement, oldest first.
template <typename Connection>
[[nodiscard]] auto prepared(Connection &connection) -> asio::awaitable<std::string> {
    return scalar(connection, "SELECT coalesce(string_agg(statement, '; ' ORDER BY prepare_time), '') "
                              "FROM pg_prepared_statements");
}

template <typename Connection>
[[nodiscard]] auto run_script(Connection &connection, std::initializer_list<std::string_view> statements)
    -> asio::awaitable<bool> {
    for (const auto statement : statements) {
        if (!(co_await connection.execute(statement, no_params))) {
            co_return false;
        }
    }
    co_return true;
}

[[nodiscard]] auto sqlstate(const atlas::pg_expected<atlas::pg::result> &result) -> std::string {
    return result ? "success" : result.error().sqlstate;
}

} // namespace

ut::suite<"async/execute_prepared"> execute_prepared_suite = [] {
    using namespace ut;

    const auto url = atlas_test::conninfo();
    if (!url) {
        skip / "requires a live server via ATLAS_TEST_CONNINFO"_test = [] {};
        return;
    }

    "a repeated statement is prepared once and takes new parameters"_test = [&url] {
        expect(run_connected(*url, 8, [](atlas::async_connection &connection) -> asio::awaitable<void> {
            for (const char *value : {"1", "2", "3"}) {
                const std::array parameters{value};
                auto result = co_await connection.execute_prepared("SELECT $1::int", parameters);
                expect(result.has_value() >> fatal);
                expect(result->get(0, 0).value().value() == std::string_view{value});
            }
            expect((co_await prepared(connection)) == "SELECT $1::int");
            expect((co_await scalar(connection, "SELECT generic_plans + custom_plans FROM pg_prepared_statements")) ==
                   "3");
        }));
    };

    "execute prepares nothing"_test = [&url] {
        expect(run_connected(*url, 8, [](atlas::async_connection &connection) -> asio::awaitable<void> {
            expect((co_await connection.execute("SELECT 1", no_params)).has_value());
            expect((co_await prepared(connection)).empty());
        }));
    };

    "a cache of size zero prepares nothing"_test = [&url] {
        expect(run_connected(*url, 0, [](atlas::async_connection &connection) -> asio::awaitable<void> {
            expect((co_await connection.execute_prepared("SELECT 1", no_params)).has_value());
            expect((co_await prepared(connection)).empty());
        }));
    };

    "evicted statements are closed on the server"_test = [&url] {
        expect(run_connected(*url, 2, [](atlas::async_connection &connection) -> asio::awaitable<void> {
            for (const auto *sql : {"SELECT 1", "SELECT 2", "SELECT 3", "SELECT 4", "SELECT 5"}) {
                expect((co_await connection.execute_prepared(sql, no_params)).has_value());
            }
            // The last eviction is closed by the next prepare.
            expect((co_await prepared(connection)) == "SELECT 3; SELECT 4; SELECT 5");
        }));
    };

    "a statement the server rejects is not recorded"_test = [&url] {
        expect(run_connected(*url, 8, [](atlas::async_connection &connection) -> asio::awaitable<void> {
            for (int attempt = 0; attempt < 2; ++attempt) {
                auto refused = co_await connection.execute_prepared("SELEC 1", no_params);
                expect(!refused.has_value() >> fatal);
                expect(refused.error().code == errc::syntax_error);
            }
            expect((co_await connection.execute_prepared("SELECT 1", no_params)).has_value());
            expect((co_await prepared(connection)) == "SELECT 1");
        }));
    };

    "a command with an embedded NUL is refused"_test = [&url] {
        expect(run_connected(*url, 8, [](atlas::async_connection &connection) -> asio::awaitable<void> {
            auto refused = co_await connection.execute_prepared(std::string_view{"SELECT 1\0", 9}, no_params);
            expect(!refused.has_value() >> fatal);
            expect(refused.error().code == errc::invalid_argument);
            expect((co_await connection.execute_prepared("SELECT 1", no_params)).has_value());
        }));
    };

    "a statement outdated by a schema change is prepared again"_test = [&url] {
        expect(run_connected(*url, 8, [](atlas::async_connection &connection) -> asio::awaitable<void> {
            constexpr std::string_view query = "SELECT id FROM atlas_prepared_altered";
            expect((co_await run_script(connection, {"DROP TABLE IF EXISTS atlas_prepared_altered",
                                                     "CREATE TABLE atlas_prepared_altered (id int)",
                                                     "INSERT INTO atlas_prepared_altered VALUES (7)"})) >>
                   fatal);
            expect((co_await connection.execute_prepared(query, no_params)).has_value());
            expect((co_await run_script(connection, {"ALTER TABLE atlas_prepared_altered ALTER id TYPE bigint"})));

            auto result = co_await connection.execute_prepared(query, no_params);

            expect(result.has_value() >> fatal);
            expect(result->get(0, 0).value().value() == std::string_view{"7"});
            expect((co_await prepared(connection)) == query);
        }));
    };

    "a schema change inside a transaction is reported and cleared"_test = [&url] {
        expect(run_connected(*url, 8, [](atlas::async_connection &connection) -> asio::awaitable<void> {
            constexpr std::string_view query = "SELECT id FROM atlas_prepared_altered_tx";
            expect((co_await run_script(connection, {"DROP TABLE IF EXISTS atlas_prepared_altered_tx",
                                                     "CREATE TABLE atlas_prepared_altered_tx (id int)"})) >>
                   fatal);
            expect((co_await connection.execute_prepared(query, no_params)).has_value());
            expect((co_await run_script(connection,
                                        {"ALTER TABLE atlas_prepared_altered_tx ALTER id TYPE bigint", "BEGIN"})));

            expect(sqlstate(co_await connection.execute_prepared(query, no_params)) == "0A000");
            expect(connection.transaction_aborted());

            expect((co_await run_script(connection, {"ROLLBACK", "BEGIN"})));
            expect((co_await connection.execute_prepared(query, no_params)).has_value());
            expect((co_await run_script(connection, {"COMMIT"})));
        }));
    };

    // The server fixes a parameter's type when it prepares the statement.
    "a parameter whose column changed type recovers"_test = [&url] {
        expect(run_connected(*url, 8, [](atlas::async_connection &connection) -> asio::awaitable<void> {
            constexpr std::string_view update = "UPDATE atlas_prepared_retyped SET n = $1";
            constexpr std::string_view remove = "DELETE FROM atlas_prepared_retyped WHERE k = $1";
            expect((co_await run_script(connection, {"DROP TABLE IF EXISTS atlas_prepared_retyped",
                                                     "CREATE TABLE atlas_prepared_retyped (n int, k text)"})) >>
                   fatal);
            const std::array<const char *, 1> small{"1"};
            const std::array<const char *, 1> large{"3000000000"};
            const std::array<const char *, 1> key{"6f1d8f0e-0000-0000-0000-000000000001"};
            expect((co_await connection.execute_prepared(update, small)).has_value());
            expect((co_await connection.execute_prepared(remove, key)).has_value());
            expect((co_await run_script(connection, {"ALTER TABLE atlas_prepared_retyped ALTER n TYPE bigint, "
                                                     "ALTER k TYPE uuid USING k::uuid"})));

            // The value itself may be at fault, so this is reported, not retried.
            expect(sqlstate(co_await connection.execute_prepared(update, large)) == "22003");
            expect(sqlstate(co_await connection.execute_prepared(update, large)) == "success");
            // The statement no longer makes sense, whatever the value.
            expect(sqlstate(co_await connection.execute_prepared(remove, key)) == "success");
        }));
    };

    "a statement the server forgot is prepared again"_test = [&url] {
        expect(run_connected(*url, 8, [](atlas::async_connection &connection) -> asio::awaitable<void> {
            expect((co_await connection.execute_prepared("SELECT 1", no_params)).has_value());
            expect((co_await run_script(connection, {"DEALLOCATE ALL"})));

            expect((co_await connection.execute_prepared("SELECT 1", no_params)).has_value());
            expect((co_await prepared(connection)) == "SELECT 1");

            expect((co_await run_script(connection, {"DEALLOCATE ALL", "BEGIN"})));
            expect(sqlstate(co_await connection.execute_prepared("SELECT 1", no_params)) == "26000");
            expect((co_await run_script(connection, {"ROLLBACK"})));
            expect((co_await connection.execute_prepared("SELECT 1", no_params)).has_value());
        }));
    };

    "an ordinary failure runs once and keeps the statement"_test = [&url] {
        expect(run_connected(*url, 8, [](atlas::async_connection &connection) -> asio::awaitable<void> {
            constexpr std::string_view insert = "INSERT INTO atlas_prepared_unique (id) VALUES ($1)";
            expect(
                (co_await run_script(connection, {"DROP TABLE IF EXISTS atlas_prepared_unique",
                                                  "CREATE TABLE atlas_prepared_unique (n serial, id int UNIQUE)"})) >>
                fatal);
            const std::array<const char *, 1> parameters{"1"};
            expect((co_await connection.execute_prepared(insert, parameters)).has_value());
            const auto name = co_await scalar(connection, "SELECT name FROM pg_prepared_statements");

            expect(sqlstate(co_await connection.execute_prepared(insert, parameters)) == "23505");

            // Every attempt takes a number, whether or not it succeeds.
            expect((co_await scalar(connection, "SELECT last_value FROM atlas_prepared_unique_n_seq")) == "2");
            expect((co_await scalar(connection, "SELECT name FROM pg_prepared_statements")) == name);
        }));
    };

    "a query that raises 0A000 itself is retried at most once"_test = [&url] {
        const auto attempts_of = [&url](bool cached) {
            std::string attempts;
            expect(run_connected(*url, 8, [&](atlas::async_connection &connection) -> asio::awaitable<void> {
                constexpr std::string_view query = "SELECT atlas_prepared_raise($1)";
                expect(
                    (co_await run_script(
                        connection,
                        {"DROP SEQUENCE IF EXISTS atlas_prepared_attempts", "CREATE SEQUENCE atlas_prepared_attempts",
                         "CREATE OR REPLACE FUNCTION atlas_prepared_raise(failing bool) RETURNS int LANGUAGE plpgsql "
                         "AS $$ BEGIN IF failing THEN PERFORM nextval('atlas_prepared_attempts'); "
                         "RAISE EXCEPTION 'unsupported' USING ERRCODE = '0A000'; END IF; RETURN 1; END $$"})) >>
                    fatal);
                if (cached) {
                    const std::array<const char *, 1> passing{"false"};
                    expect((co_await connection.execute_prepared(query, passing)).has_value());
                }
                const std::array<const char *, 1> failing{"true"};
                expect(sqlstate(co_await connection.execute_prepared(query, failing)) == "0A000");
                attempts = co_await scalar(connection, "SELECT last_value FROM atlas_prepared_attempts");
            }));
            return attempts;
        };
        expect(attempts_of(true) == "2");
        expect(attempts_of(false) == "1");
    };

    "a prepare that times out leaves nothing behind"_test = [&url] {
        expect(run_connected(*url, 8, [&url](atlas::async_connection &connection) -> asio::awaitable<void> {
            constexpr std::string_view query = "SELECT id FROM atlas_prepared_locked";
            expect((co_await run_script(connection, {"DROP TABLE IF EXISTS atlas_prepared_locked",
                                                     "CREATE TABLE atlas_prepared_locked (id int)"})) >>
                   fatal);
            auto blocker = co_await atlas::async_connection::connect(co_await asio::this_coro::executor, *url);
            expect(blocker.has_value() >> fatal);
            expect((co_await run_script(*blocker, {"BEGIN", "LOCK TABLE atlas_prepared_locked"})) >> fatal);

            auto blocked = co_await atlas::with_timeout<atlas::pg::result>(
                200ms, connection, connection.execute_prepared(query, no_params));
            expect(!blocked.has_value() >> fatal);
            expect(blocked.error().code == errc::query_canceled);
            expect(connection.is_alive() >> fatal);
            expect((co_await run_script(*blocker, {"ROLLBACK"})));

            // In a transaction, where a name the server does not have is an error.
            expect((co_await run_script(connection, {"BEGIN"})));
            expect((co_await connection.execute_prepared(query, no_params)).has_value());
            expect((co_await run_script(connection, {"COMMIT"})));
            expect((co_await prepared(connection)) == query);
        }));
    };

    "a moved connection keeps its statements"_test = [&url] {
        expect(run_connected(*url, 8, [](atlas::async_connection &connection) -> asio::awaitable<void> {
            expect((co_await connection.execute_prepared("SELECT 1", no_params)).has_value());
            auto moved = std::move(connection);
            expect((co_await moved.execute_prepared("SELECT 1", no_params)).has_value());
            expect((co_await prepared(moved)) == "SELECT 1");

            auto orphan = co_await connection.execute_prepared("SELECT 1", no_params);
            expect(!orphan.has_value() >> fatal);
            expect(orphan.error().code == errc::invalid_state);
        }));
    };

    "a pool passes its cache size on, and a replaced connection starts empty"_test = [&url] {
        asio::io_context context;
        atlas::pool pool{context.get_executor(),
                         atlas::pool_config{.url = *url, .max_size = 1, .timeout = 5s, .statement_cache_size = 1}};
        expect(atlas_test::run_on(context, [&]() -> asio::awaitable<bool> {
            expect((co_await pool.execute_prepared("SELECT 1", no_params)).has_value());
            expect((co_await pool.execute_prepared("SELECT 2", no_params)).has_value());
            expect((co_await pool.execute_prepared("SELECT 3", no_params)).has_value());
            expect((co_await prepared(pool)) == "SELECT 2; SELECT 3");
            {
                auto lease = co_await pool.acquire();
                expect(lease.has_value() >> fatal);
                lease->invalidate();
            }
            expect((co_await pool.execute_prepared("SELECT 3", no_params)).has_value());
            expect((co_await prepared(pool)) == "SELECT 3");
            co_return true;
        }()));
    };

    "a transaction shares the statements of its connection"_test = [&url] {
        asio::io_context context;
        atlas::pool pool{context.get_executor(), atlas::pool_config{.url = *url, .max_size = 1, .timeout = 5s}};
        expect(atlas_test::run_on(context, [&]() -> asio::awaitable<bool> {
            expect((co_await pool.execute_prepared("SELECT 1", no_params)).has_value());
            auto transaction = co_await pool.begin();
            expect(transaction.has_value() >> fatal);
            expect((co_await transaction->execute_prepared("SELECT 1", no_params)).has_value());
            expect((co_await prepared(*transaction)) == "SELECT 1");
            expect((co_await transaction->rollback()).has_value());

            auto finished = co_await transaction->execute_prepared("SELECT 1", no_params);
            expect(!finished.has_value() >> fatal);
            expect(finished.error().code == errc::invalid_state);
            co_return true;
        }()));
    };
};
