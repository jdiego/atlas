// Covers the isolation level and access mode chosen when a transaction starts.
#include <boost/ut.hpp>

#include "../../async/async_test_support.hpp"
#include "atlas/atlas.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/io_context.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace ut = boost::ut;
namespace asio = boost::asio;
using namespace std::chrono_literals;

namespace transaction_options_fixture {

struct Account {
    std::int64_t id{};
    std::int64_t balance{};
};

constexpr auto atlas_mapping(Account *) {
    return atlas::make_table<Account>("atlas_phase2_txoptions",
                                      atlas::make_column("id", &Account::id, atlas::primary_key()),
                                      atlas::make_column("balance", &Account::balance));
}

// A view over the settings of the transaction that reads it, so a test sees what
// PostgreSQL applied rather than what Atlas asked for.
struct Settings {
    std::int64_t id{};
    std::string isolation{};
    std::string read_only{};

    auto operator==(const Settings &) const -> bool = default;
};

constexpr auto atlas_mapping(Settings *) {
    return atlas::make_table<Settings>(
        "atlas_phase2_txsettings", atlas::make_column("id", &Settings::id, atlas::primary_key()),
        atlas::make_column("isolation", &Settings::isolation), atlas::make_column("read_only", &Settings::read_only));
}

// Runs `body(pool)` on `connections` connections, with accounts 1 and 2 holding 100 each.
template <typename Body>
[[nodiscard]] auto run_seeded(const std::string &connection, std::size_t connections, Body body) -> bool {
    asio::io_context context;
    atlas::pool_config configuration;
    configuration.url = connection;
    configuration.max_size = connections;
    configuration.timeout = 5s;
    atlas::pool pool{context.get_executor(), configuration};

    return atlas_test::run_on(context, [&]() -> asio::awaitable<bool> {
        const std::string statements[] = {
            "DROP VIEW IF EXISTS atlas_phase2_txsettings",
            "DROP TABLE IF EXISTS atlas_phase2_txoptions",
            atlas::create_table_sql(atlas::mapping_of<Account>()),
            "INSERT INTO atlas_phase2_txoptions VALUES (1, 100), (2, 100)",
            "CREATE VIEW atlas_phase2_txsettings AS SELECT 1::bigint AS id, "
            "current_setting('transaction_isolation') AS isolation, "
            "current_setting('transaction_read_only') AS read_only",
        };
        for (const auto &statement : statements) {
            if (!(co_await pool.execute(statement, std::span<const char *const>{}))) {
                co_return false;
            }
        }
        co_await body(pool);
        co_return true;
    }());
}

// The settings a session transaction started with `options` runs under.
[[nodiscard]] auto session_settings(atlas::session &session, atlas::transaction_options options)
    -> atlas::pg_awaitable<Settings> {
    auto transaction = co_await session.transaction(options);
    if (!transaction) {
        co_return std::unexpected(transaction.error());
    }
    auto settings = co_await transaction->get<Settings>(1);
    if (auto ended = co_await transaction->rollback(); !ended) {
        co_return std::unexpected(ended.error());
    }
    co_return settings;
}

[[nodiscard]] auto show(atlas::transaction &transaction, std::string_view setting) -> asio::awaitable<std::string> {
    auto shown = co_await transaction.execute("SHOW " + std::string{setting}, std::span<const char *const>{});
    if (!shown) {
        co_return shown.error().message;
    }
    co_return std::string{shown->get(0, 0).value_or(std::nullopt).value_or("NULL")};
}

} // namespace transaction_options_fixture

ut::suite<"runtime/transaction_options"> transaction_options_suite = [] {
    using namespace ut;
    using atlas::access_mode;
    using atlas::isolation_level;
    using atlas::transaction_options;
    using atlas::detail::begin_statement;

    "unset options leave BEGIN to the server's defaults"_test = [] { expect(begin_statement({}) == "BEGIN"); };

    "each isolation level is named in BEGIN"_test = [] {
        expect(begin_statement({.isolation = isolation_level::read_committed}) ==
               "BEGIN ISOLATION LEVEL READ COMMITTED");
        expect(begin_statement({.isolation = isolation_level::repeatable_read}) ==
               "BEGIN ISOLATION LEVEL REPEATABLE READ");
        expect(begin_statement({.isolation = isolation_level::serializable}) == "BEGIN ISOLATION LEVEL SERIALIZABLE");
    };

    "each access mode is named in BEGIN"_test = [] {
        expect(begin_statement({.access = access_mode::read_write}) == "BEGIN READ WRITE");
        expect(begin_statement({.access = access_mode::read_only}) == "BEGIN READ ONLY");
    };

    "both options share one BEGIN"_test = [] {
        expect(begin_statement({.isolation = isolation_level::serializable, .access = access_mode::read_only}) ==
               "BEGIN ISOLATION LEVEL SERIALIZABLE, READ ONLY");
    };

    "a value outside its enum is refused instead of ignored"_test = [] {
        const auto isolation = begin_statement({.isolation = static_cast<isolation_level>(42)});
        expect(!isolation.has_value() >> fatal);
        expect(isolation.error().code == atlas::pg::errc::invalid_argument);

        const auto access = begin_statement({.access = static_cast<access_mode>(42)});
        expect(!access.has_value() >> fatal);
        expect(access.error().code == atlas::pg::errc::invalid_argument);

        // 256 would wrap to the weakest level if the enums were one byte wide.
        expect(!begin_statement({.isolation = static_cast<isolation_level>(256)}).has_value());
        expect(!begin_statement({.access = static_cast<access_mode>(256)}).has_value());
    };
};

ut::suite<"runtime/transaction_options/integration"> transaction_options_integration_suite = [] {
    using namespace ut;
    using namespace transaction_options_fixture;
    using atlas::access_mode;
    using atlas::isolation_level;
    using atlas::transaction_options;

    const auto connection = atlas_test::conninfo();
    if (!connection) {
        skip / "requires a live server via ATLAS_TEST_CONNINFO"_test = [] {};
        return;
    }

    "a session transaction runs under the options it was given"_test = [&connection] {
        expect(run_seeded(*connection, 1, [](atlas::pool &pool) -> asio::awaitable<void> {
            atlas::database database{pool};
            atlas::session session{database};

            auto strict = co_await session_settings(
                session, {.isolation = isolation_level::serializable, .access = access_mode::read_only});
            expect(strict.has_value() >> fatal);
            expect(*strict == Settings{1, "serializable", "on"});

            auto repeatable = co_await session_settings(session, {.isolation = isolation_level::repeatable_read});
            expect(repeatable.has_value() >> fatal);
            expect(repeatable->isolation == "repeatable read");
        }));
    };

    "options do not outlive their transaction on a reused connection"_test = [&connection] {
        expect(run_seeded(*connection, 1, [](atlas::pool &pool) -> asio::awaitable<void> {
            atlas::database database{pool};
            atlas::session session{database};

            auto before = co_await session_settings(session, {});
            auto strict = co_await session_settings(
                session, {.isolation = isolation_level::serializable, .access = access_mode::read_only});
            auto after = co_await session_settings(session, {});

            expect((before.has_value() && strict.has_value() && after.has_value()) >> fatal);
            expect(*before != *strict);
            expect(*after == *before);
        }));
    };

    "a pool and a database accept the same options"_test = [&connection] {
        expect(run_seeded(*connection, 2, [](atlas::pool &pool) -> asio::awaitable<void> {
            constexpr transaction_options options{.isolation = isolation_level::serializable,
                                                  .access = access_mode::read_only};
            atlas::database database{pool};

            auto from_pool = co_await pool.begin(options);
            auto from_database = co_await database.begin(options);

            expect((from_pool.has_value() && from_database.has_value()) >> fatal);
            for (auto *transaction : {&*from_pool, &*from_database}) {
                expect((co_await show(*transaction, "transaction_isolation")) == "serializable");
                expect((co_await show(*transaction, "transaction_read_only")) == "on");
                expect((co_await transaction->rollback()).has_value());
            }
        }));
    };

    "an invalid option starts no transaction and leaves the session usable"_test = [&connection] {
        expect(run_seeded(*connection, 1, [](atlas::pool &pool) -> asio::awaitable<void> {
            atlas::database database{pool};
            atlas::session session{database};

            auto refused = co_await session.transaction({.isolation = static_cast<isolation_level>(42)});

            expect(!refused.has_value() >> fatal);
            expect(refused.error().code == atlas::pg::errc::invalid_argument);
            expect((co_await session.get<Account>(1)).has_value());
        }));
    };

    "a write in a read-only transaction has its own error"_test = [&connection] {
        expect(run_seeded(*connection, 1, [](atlas::pool &pool) -> asio::awaitable<void> {
            atlas::database database{pool};
            atlas::session session{database};
            auto transaction = co_await session.transaction({.access = access_mode::read_only});
            expect(transaction.has_value() >> fatal);
            expect((co_await transaction->get<Account>(1)).has_value());

            auto refused = co_await transaction->update(Account{1, 0});

            expect(!refused.has_value() >> fatal);
            expect(refused.error().code == atlas::pg::errc::read_only_transaction);
            expect((co_await transaction->rollback()).has_value());
            auto untouched = co_await session.get<Account>(1);
            expect(untouched.has_value() >> fatal);
            expect(untouched->balance == 100_ll);
        }));
    };

    // Each transaction reads both accounts and empties a different one. Under
    // weaker isolation both commit, and the total each one checked is wrong.
    "a serializable conflict at commit is retryable from the same session"_test = [&connection] {
        expect(run_seeded(*connection, 2, [](atlas::pool &pool) -> asio::awaitable<void> {
            constexpr transaction_options serializable{.isolation = isolation_level::serializable};
            atlas::database database{pool};
            atlas::session first_session{database};
            atlas::session second_session{database};
            auto first = co_await first_session.transaction(serializable);
            auto second = co_await second_session.transaction(serializable);
            expect((first.has_value() && second.has_value()) >> fatal);
            expect((co_await first->select<Account>().all()).has_value());
            expect((co_await second->select<Account>().all()).has_value());
            expect((co_await first->update(Account{1, 0})).has_value());
            expect((co_await second->update(Account{2, 0})).has_value());
            expect((co_await first->commit()).has_value());

            auto conflict = co_await second->commit();

            expect(!conflict.has_value() >> fatal);
            expect(conflict.error().code == atlas::pg::errc::serialization_failure);
            expect(conflict.error().is_retryable());

            // The failed handle is finished, so nothing on it can look saved.
            auto repeated = co_await second->commit();
            expect(!repeated.has_value() >> fatal);
            expect(repeated.error().code == atlas::pg::errc::invalid_state);
            auto late = co_await second->update(Account{2, 0});
            expect(!late.has_value() >> fatal);
            expect(late.error().code == atlas::pg::errc::invalid_state);

            auto retry = co_await second_session.transaction(serializable);
            expect(retry.has_value() >> fatal);
            auto kept = co_await retry->get<Account>(2);
            expect(kept.has_value() >> fatal);
            expect(kept->balance == 100_ll);
            expect((co_await retry->update(Account{2, 0})).has_value());
            expect((co_await retry->commit()).has_value());
        }));
    };

    "a session is free once a commit reports a rollback"_test = [&connection] {
        expect(run_seeded(*connection, 1, [](atlas::pool &pool) -> asio::awaitable<void> {
            atlas::database database{pool};
            atlas::session session{database};
            auto transaction = co_await session.transaction({.access = access_mode::read_only});
            expect(transaction.has_value() >> fatal);
            expect(!(co_await transaction->update(Account{1, 0})).has_value());

            auto committed = co_await transaction->commit();

            expect(!committed.has_value() >> fatal);
            expect(committed.error().code == atlas::pg::errc::transaction_aborted);
            expect((co_await session.get<Account>(1)).has_value());
        }));
    };
};
