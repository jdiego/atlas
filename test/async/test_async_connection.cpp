// Exercises atlas::async_connection against a real server. Integration suites
// are skipped unless ATLAS_TEST_CONNINFO points at a reachable database.

#include "async_test_support.hpp"

#include "async/detail/connect_poll_state.hpp"
#include "async/detail/result_status.hpp"
#include "atlas/async/async_connection.hpp"
#include "atlas/async/timeout.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/ut.hpp>

#include <array>
#include <chrono>
#include <concepts>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace ut = boost::ut;
namespace asio = boost::asio;
using namespace std::chrono_literals;

namespace {

using atlas::pg::errc;
using atlas_test::conninfo;
using atlas_test::run_on;

constexpr std::span<const char *const> no_params{};

static_assert(
    std::same_as<decltype(std::declval<atlas::async_connection &>().request_cancel()), atlas::pg_awaitable<void>>);

// Every query below is wrapped in a deadline: a regression that leaves receive()
// waiting on a socket that will never become readable should fail the suite, not
// hang the whole test binary.
auto execute_with_deadline(atlas::async_connection &conn, std::string_view sql)
    -> asio::awaitable<std::expected<atlas::pg::result, atlas::pg::error>> {
    co_return co_await atlas::with_timeout<atlas::pg::result>(5s, conn.execute(sql, no_params));
}

// Whether a connection opens when the server gives it this DateStyle.
auto connect_with_date_style(const std::string &url, std::string_view style)
    -> std::expected<void, atlas::pg::error> {
    asio::io_context ctx;
    return run_on(ctx, [&]() -> asio::awaitable<std::expected<void, atlas::pg::error>> {
        const auto conn = co_await atlas::async_connection::connect(
            ctx.get_executor(), atlas_test::with_setting(url, "DateStyle", style));
        if (!conn) {
            co_return std::unexpected(conn.error());
        }
        co_return std::expected<void, atlas::pg::error>{};
    }());
}

// async_connection has no default constructor, so the expected<> it comes
// wrapped in cannot cross co_spawn's completion handler. Report just the error
// code instead; nullopt means the connection unexpectedly succeeded.
auto connect_failure(asio::io_context &ctx, std::string_view url) -> asio::awaitable<std::optional<errc>> {
    auto res = co_await atlas::async_connection::connect(ctx.get_executor(), url);
    if (res) {
        co_return std::nullopt;
    }
    co_return res.error().code;
}

} // namespace

ut::suite<"async/connection/unit"> async_connection_unit_suite = [] {
    using namespace ut;

    "connecting to a closed port fails instead of hanging"_test = [] {
        asio::io_context ctx;

        const auto code = run_on(ctx, connect_failure(ctx, atlas_test::unreachable_conninfo));

        expect(code.has_value()) << "a connection to a closed port succeeded";
        if (code) {
            expect(*code == errc::connection_failure);
        }
    };

    "an empty connection string fails cleanly"_test = [] {
        asio::io_context ctx;

        const auto code = run_on(ctx, connect_failure(ctx, "host= port=0"));

        expect(code.has_value());
    };

    "an embedded NUL in async conninfo is rejected"_test = [] {
        asio::io_context ctx;
        std::string conninfo_with_nul{"host=127.0.0.1 port=1"};
        conninfo_with_nul.push_back('\0');
        conninfo_with_nul.append(" dbname=ignored");

        const auto code = run_on(ctx, connect_failure(ctx, conninfo_with_nul));

        expect(code.has_value());
        if (code) {
            expect(*code == errc::invalid_argument);
        }
    };

    "unsupported protocol transitions are not ordinary results"_test = [] {
        using atlas::detail::async_result_disposition;
        using atlas::detail::classify_async_result;

        expect(classify_async_result(PGRES_COPY_OUT) == async_result_disposition::unsupported_copy);
        expect(classify_async_result(PGRES_COPY_IN) == async_result_disposition::unsupported_copy);
        expect(classify_async_result(PGRES_COPY_BOTH) == async_result_disposition::unsupported_copy);
        expect(classify_async_result(PGRES_PIPELINE_ABORTED) == async_result_disposition::error);
    };

    "the connection handshake waits for writability before its first poll"_test = [] {
        using atlas::detail::connect_poll_action;
        using atlas::detail::connect_poll_action_for;
        using atlas::detail::initial_connect_poll_status;

        expect(initial_connect_poll_status == PGRES_POLLING_WRITING);
        expect(connect_poll_action_for(initial_connect_poll_status) == connect_poll_action::wait_write);
    };
};

ut::suite<"async/connection/integration"> async_connection_integration_suite = [] {
    using namespace ut;

    const auto url = conninfo();
    if (!url) {
        // Reported rather than silently contributing zero tests, so a CI run
        // without a server is visibly uncovered instead of looking green.
        skip / "requires a live server via ATLAS_TEST_CONNINFO"_test = [] {};
        return;
    }

    "connect reports a live backend"_test = [&url] {
        asio::io_context ctx;

        const bool ran = run_on(ctx, [&]() -> asio::awaitable<bool> {
            auto conn = co_await atlas::async_connection::connect(ctx.get_executor(), *url);
            expect(conn.has_value()) << (conn ? "" : conn.error().message);
            if (!conn) {
                co_return false;
            }

            expect(conn->is_alive());
            expect(conn->is_nonblocking()) << "the async factory returned a blocking libpq connection";
            expect(conn->socket_fd() >= 0);
            expect(conn->backend_pid() > 0);
            co_return true;
        }());

        expect(ran);
    };

    "connect refuses a DateStyle that is not ISO"_test = [&url] {
        for (const std::string_view style : {"German", "SQL", "Postgres"}) {
            const auto conn = connect_with_date_style(*url, style);
            expect(!conn.has_value() >> fatal) << style;
            expect(conn.error().code == errc::invalid_state);
            expect(!conn.error().is_retryable());
            expect(conn.error().message.contains(style)) << conn.error().message;
        }
    };

    "connect accepts every ISO DateStyle"_test = [&url] {
        for (const std::string_view style : {"ISO", "DMY", "YMD"}) {
            const auto conn = connect_with_date_style(*url, style);
            expect(conn.has_value()) << style << (conn ? "" : conn.error().message);
        }
    };

    "a single query returns its row"_test = [&url] {
        asio::io_context ctx;

        const bool ran = run_on(ctx, [&]() -> asio::awaitable<bool> {
            auto conn = co_await atlas::async_connection::connect(ctx.get_executor(), *url);
            if (!conn) {
                expect(false) << conn.error().message;
                co_return false;
            }

            auto res = co_await execute_with_deadline(*conn, "SELECT 1");
            expect(res.has_value()) << (res ? "" : res.error().message);
            if (res) {
                expect(res->rows() == 1_ul);
                expect(res->columns() == 1_ul);
            }
            co_return true;
        }());

        expect(ran);
    };

    // Regression: receive() used to wait for readability before draining what
    // libpq had already buffered, so the terminating sentinel of the first query
    // was never read and the second query waited on a socket that stayed quiet.
    "consecutive queries reuse the same connection"_test = [&url] {
        asio::io_context ctx;

        const bool ran = run_on(ctx, [&]() -> asio::awaitable<bool> {
            auto conn = co_await atlas::async_connection::connect(ctx.get_executor(), *url);
            if (!conn) {
                expect(false) << conn.error().message;
                co_return false;
            }

            for (int i = 0; i < 3; ++i) {
                auto res = co_await execute_with_deadline(*conn, "SELECT 1");
                expect(res.has_value()) << "query " << i << " did not complete";
                if (!res) {
                    co_return false;
                }
            }
            co_return true;
        }());

        expect(ran);
    };

    // Regression: execute() used to return on the first error result without
    // reading the sentinel, handing back a connection that could not be reused.
    "a failed query leaves the connection usable"_test = [&url] {
        asio::io_context ctx;

        const bool ran = run_on(ctx, [&]() -> asio::awaitable<bool> {
            auto conn = co_await atlas::async_connection::connect(ctx.get_executor(), *url);
            if (!conn) {
                expect(false) << conn.error().message;
                co_return false;
            }

            auto bad = co_await execute_with_deadline(*conn, "SELECT * FROM table_that_does_not_exist");
            expect(!bad.has_value());
            expect(bad.error().code == errc::undefined_table);

            auto good = co_await execute_with_deadline(*conn, "SELECT 1");
            expect(good.has_value()) << "the connection was not drained after the error";
            co_return true;
        }());

        expect(ran);
    };

    "transaction state reports an aborted explicit transaction"_test = [&url] {
        asio::io_context ctx;

        const bool ran = run_on(ctx, [&]() -> asio::awaitable<bool> {
            auto conn = co_await atlas::async_connection::connect(ctx.get_executor(), *url);
            if (!conn) {
                expect(false) << conn.error().message;
                co_return false;
            }

            expect(!conn->transaction_aborted());

            auto begin = co_await conn->execute("BEGIN", no_params);
            expect(begin.has_value());
            expect(!conn->transaction_aborted());

            auto failed = co_await conn->execute("DO $$ BEGIN RAISE EXCEPTION 'retry' USING ERRCODE = '40001'; END $$",
                                                 no_params);
            expect(!failed.has_value());
            if (!failed) {
                expect(failed.error().code == errc::serialization_failure);
            }
            expect(conn->transaction_aborted());

            auto rollback = co_await conn->execute("ROLLBACK", no_params);
            expect(rollback.has_value());
            expect(!conn->transaction_aborted());
            co_return true;
        }());

        expect(ran);
    };

    // Regression: send_query passed string_view::data() straight to libpq, which
    // reads until a NUL that a view does not promise.
    "a non-terminated string_view is not read past its end"_test = [&url] {
        asio::io_context ctx;

        const bool ran = run_on(ctx, [&]() -> asio::awaitable<bool> {
            auto conn = co_await atlas::async_connection::connect(ctx.get_executor(), *url);
            if (!conn) {
                expect(false) << conn.error().message;
                co_return false;
            }

            const std::string buffer = "SELECT 1 AND THIS TRAILING TEXT IS NOT SQL";
            const std::string_view sql = std::string_view{buffer}.substr(0, 8); // "SELECT 1"

            auto res = co_await execute_with_deadline(*conn, sql);
            expect(res.has_value()) << "libpq read past the end of the view";
            if (res) {
                expect(res->rows() == 1_ul);
            }
            co_return true;
        }());

        expect(ran);
    };

    "embedded NUL SQL is rejected without consuming the connection"_test = [&url] {
        asio::io_context ctx;

        const bool ran = run_on(ctx, [&]() -> asio::awaitable<bool> {
            auto conn = co_await atlas::async_connection::connect(ctx.get_executor(), *url);
            if (!conn) {
                expect(false) << conn.error().message;
                co_return false;
            }

            std::string sql{"SELECT 1"};
            sql.push_back('\0');
            sql.append("; SELECT 2");

            auto sent = conn->send_query(sql, no_params);
            expect(!sent.has_value());
            if (!sent) {
                expect(sent.error().code == errc::invalid_argument);
            }

            auto executed = co_await conn->execute(sql, no_params);
            expect(!executed.has_value());
            if (!executed) {
                expect(executed.error().code == errc::invalid_argument);
            }

            auto usable = co_await conn->execute("SELECT 1", no_params);
            expect(usable.has_value()) << (usable ? "" : usable.error().message);
            co_return !sent && !executed && usable.has_value();
        }());

        expect(ran);
    };

    "parameters are bound rather than interpolated"_test = [&url] {
        asio::io_context ctx;

        const bool ran = run_on(ctx, [&]() -> asio::awaitable<bool> {
            auto conn = co_await atlas::async_connection::connect(ctx.get_executor(), *url);
            if (!conn) {
                expect(false) << conn.error().message;
                co_return false;
            }

            const std::array<const char *, 1> params{"42"};
            auto res = co_await atlas::with_timeout<atlas::pg::result>(5s, conn->execute("SELECT $1::int", params));

            expect(res.has_value()) << (res ? "" : res.error().message);
            if (res) {
                auto field = res->get(0, 0);
                expect(field.has_value());
                expect(field->has_value());
                expect(**field == std::string_view{"42"});
            }
            co_return true;
        }());

        expect(ran);
    };

    "send_query classifies an active command as invalid_state"_test = [&url] {
        asio::io_context ctx;

        const bool ran = run_on(ctx, [&]() -> asio::awaitable<bool> {
            auto conn = co_await atlas::async_connection::connect(ctx.get_executor(), *url);
            if (!conn) {
                expect(false) << conn.error().message;
                co_return false;
            }

            auto first = conn->send_query("SELECT pg_sleep(0.1)", no_params);
            expect(first.has_value()) << (first ? "" : first.error().message);

            auto overlapping = conn->send_query("SELECT 1", no_params);
            expect(!overlapping.has_value());
            if (!overlapping) {
                expect(overlapping.error().code == errc::invalid_state);
            }

            for (;;) {
                auto received = co_await conn->receive();
                expect(received.has_value()) << (received ? "" : received.error().message);
                if (!received || !received->has_value()) {
                    break;
                }
            }
            co_return true;
        }());

        expect(ran);
    };

    "send_query classifies a dead transport as connection_failure"_test = [&url] {
        asio::io_context ctx;

        const bool ran = run_on(ctx, [&]() -> asio::awaitable<bool> {
            auto conn = co_await atlas::async_connection::connect(ctx.get_executor(), *url);
            if (!conn) {
                expect(false) << conn.error().message;
                co_return false;
            }

            const auto started = std::chrono::steady_clock::now();
            auto terminated = co_await atlas::with_timeout<atlas::pg::result>(
                2s, *conn, conn->execute("SELECT pg_terminate_backend(pg_backend_pid())", no_params));
            const auto elapsed = std::chrono::steady_clock::now() - started;

            expect(!terminated.has_value()) << "the backend survived pg_terminate_backend";
            if (!terminated) {
                expect(terminated.error().code == errc::connection_failure)
                    << "dead transport was hidden by the timeout watchdog";
            }
            expect(elapsed < 2s) << "execute tried to drain a dead transport";

            auto sent = conn->send_query("SELECT 1", no_params);
            expect(!sent.has_value());
            if (!sent) {
                expect(sent.error().code == errc::connection_failure);
            }
            co_return true;
        }());

        expect(ran);
    };

    "a timed out query is cancelled and the connection is reusable"_test = [&url] {
        asio::io_context ctx;

        const bool ran = run_on(ctx, [&]() -> asio::awaitable<bool> {
            auto conn = co_await atlas::async_connection::connect(ctx.get_executor(), *url);
            if (!conn) {
                expect(false) << conn.error().message;
                co_return false;
            }

            const auto started = std::chrono::steady_clock::now();
            auto timed_out = co_await atlas::with_timeout<atlas::pg::result>(
                50ms, *conn, conn->execute("SELECT pg_sleep(10)", no_params));
            const auto elapsed = std::chrono::steady_clock::now() - started;

            expect(!timed_out.has_value());
            if (!timed_out) {
                expect(timed_out.error().code == errc::query_canceled);
            }
            expect(elapsed < 2s) << "cancellation blocked the executor";

            auto reused = co_await conn->execute("SELECT 1", no_params);
            expect(reused.has_value()) << "the cancelled result stream was not drained";
            co_return true;
        }());

        expect(ran);
    };
};
