#include "server.hpp"

#include "atlas/pg/result.hpp"
#include "atlas/pg/types.hpp"
#include "text.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <expected>
#include <format>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

namespace atlas::migrate::detail {

namespace {

// SPEC-0011, rule 13. It never changes, or two releases could run at once.
constexpr std::string_view take_lock_sql = "SELECT pg_catalog.pg_try_advisory_lock(418565087603)";
constexpr std::string_view give_lock_back_sql = "SELECT pg_catalog.pg_advisory_unlock(418565087603)";
// pg_locks splits a key of 64 bits in two, and then objsubid is 1.
constexpr std::string_view find_lock_sql = R"(
SELECT EXISTS (
    SELECT FROM pg_catalog.pg_locks l JOIN pg_catalog.pg_database d ON d.oid = l.database
    WHERE d.datname = pg_catalog.current_database() AND l.locktype = 'advisory' AND l.granted AND l.objsubid = 1
      AND ((l.classid::bigint << 32) | l.objid::bigint) = 418565087603))";

// PostgreSQL has transaction_timeout since version 17, so this sets those that it has.
constexpr std::string_view turn_timeouts_off_sql = R"(
SELECT pg_catalog.set_config(name, '0', false) FROM pg_catalog.pg_settings
WHERE name IN ('lock_timeout', 'statement_timeout', 'transaction_timeout'))";

// The tag is what tells: ROLLBACK TO SAVEPOINT has the tag ROLLBACK, and END has COMMIT.
[[nodiscard]] auto controls_transaction(std::string_view command_tag) -> bool {
    constexpr std::array<std::string_view, 5> tags{"BEGIN", "START TRANSACTION", "COMMIT", "ROLLBACK",
                                                   "PREPARE TRANSACTION"};
    return std::ranges::contains(tags, command_tag);
}

[[nodiscard]] auto copies_with_client(pg::result_status status) -> bool {
    return status == pg::result_status::copy_in || status == pg::result_status::copy_out ||
           status == pg::result_status::copy_both;
}

} // namespace

auto describe_error(const pg::error &problem) -> std::string {
    return problem.sqlstate.empty() ? problem.message
                                    : std::format("{}\nSQLSTATE: {}", problem.message, problem.sqlstate);
}

auto error_while(std::string_view doing, const pg::error &problem) -> std::unexpected<pg::error> {
    auto described = problem;
    described.message = std::format("Error while {}: {}", doing, describe_error(problem));
    return std::unexpected(std::move(described));
}

auto open_connection(const std::string &conninfo) -> std::expected<pg::connection, pg::error> {
    if (!pg::connection::is_valid_conninfo(conninfo)) {
        return std::unexpected(pg::error{"The connection string is not valid.", pg::errc::invalid_argument});
    }
    auto connection = pg::connection::connect(conninfo);
    if (!connection) {
        return error_while("connecting to the database", connection.error());
    }
    const auto prepared = connection->exec("SET client_encoding = 'UTF8';"
                                           "SET SESSION CHARACTERISTICS AS TRANSACTION"
                                           " ISOLATION LEVEL READ COMMITTED, READ WRITE");
    if (!prepared) {
        return error_while("preparing the connection", prepared.error());
    }
    return connection;
}

auto describe_connection(pg::connection &connection) -> std::expected<std::string, pg::error> {
    const auto found = connection.exec("SELECT pg_catalog.current_database(), current_user");
    if (!found) {
        return error_while("reading the name of the database", found.error());
    }
    const auto text = [&](std::size_t column) {
        return printable(found->get(0, column).value_or(std::nullopt).value_or(""));
    };
    return std::format("Database {}, role {}, server {}, port {}", text(0), text(1), printable(connection.host()),
                       connection.port());
}

auto take_lock(pg::connection &connection, bool &says_waiting, std::ostream &output) -> std::expected<void, pg::error> {
    while (true) {
        // Each try is a statement of its own, so nothing is open between two of them. A
        // runner that waited inside the server would block CREATE INDEX CONCURRENTLY.
        const auto taken = connection.exec(take_lock_sql);
        if (!taken) {
            return error_while("taking the lock of the migrations", taken.error());
        }
        if (taken->get(0, 0).value_or(std::nullopt) == "t") {
            return {};
        }
        if (std::exchange(says_waiting, false)) {
            output << "Another runner is changing this database; waiting for it to finish.\n" << std::flush;
        }
        std::this_thread::sleep_for(std::chrono::seconds{1});
    }
}

void give_lock_back(pg::connection &connection) {
    // If this fails, the lock goes when the connection closes.
    [[maybe_unused]] const auto given = connection.exec(give_lock_back_sql);
}

auto is_lock_taken(pg::connection &connection) -> std::expected<bool, pg::error> {
    const auto found = connection.exec(find_lock_sql);
    if (!found) {
        return error_while("looking for another runner", found.error());
    }
    return found->get(0, 0).value_or(std::nullopt) == "t";
}

auto begin_transaction(pg::connection &connection) -> std::expected<void, pg::error> {
    return connection.exec("BEGIN ISOLATION LEVEL READ COMMITTED READ WRITE").transform([](const auto &) {});
}

auto commit_transaction(pg::connection &connection, std::string_view what) -> std::expected<void, pg::error> {
    const auto doing = std::format("committing {}", what);
    const auto committed = connection.exec("COMMIT");
    if (!committed) {
        auto failure = error_while(doing, committed.error());
        if (!connection.is_alive()) {
            failure.error().message += "\nThe connection was lost, so the result is not known. To see it, run: status";
        }
        return failure;
    }
    // PostgreSQL also reports success when it turns the commit into a rollback.
    if (committed->command_tag() != "COMMIT") {
        return error_while(doing, {"PostgreSQL rolled the transaction back.", pg::errc::transaction_aborted});
    }
    return {};
}

void roll_back(pg::connection &connection) {
    if (connection.in_transaction()) {
        [[maybe_unused]] const auto ended = connection.exec("ROLLBACK");
    }
}

auto turn_timeouts_off(pg::connection &connection) -> std::expected<void, pg::error> {
    if (const auto set = connection.exec(turn_timeouts_off_sql); !set) {
        return error_while("turning the timeouts off", set.error());
    }
    return {};
}

auto run_section(pg::connection &connection, std::string_view sql) -> section_result {
    section_result section;
    const auto fail = [&](pg::error problem) {
        if (!section.failure) {
            section.failure = std::move(problem);
        }
    };
    if (auto sent = connection.send_query(sql); !sent) {
        fail(std::move(sent.error()));
        return section;
    }
    while (true) {
        auto next = connection.next_result();
        if (!next) {
            fail(std::move(next.error()));
            if (!connection.is_alive()) {
                return section;
            }
            continue;
        }
        if (!*next) {
            return section;
        }
        const auto &result = **next;
        if (copies_with_client(result.status())) {
            fail({"up.sql cannot COPY from the client or to it.", pg::errc::invalid_argument});
            if (!connection.cancel_copy()) {
                return section;
            }
        } else if (section.transaction_command.empty() && controls_transaction(result.command_tag())) {
            section.transaction_command = result.command_tag();
        }
    }
}

} // namespace atlas::migrate::detail
