#include <boost/ut.hpp>

#include "atlas/atlas.hpp"
#include "../../async/async_test_support.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/experimental/awaitable_operators.hpp>
#include <boost/asio/io_context.hpp>

#include <chrono>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <type_traits>

namespace ut = boost::ut;
namespace asio = boost::asio;
using namespace std::chrono_literals;

namespace session_fixture {

struct User {
    std::int64_t id{};
    std::string name{};
    std::optional<std::string> email;
};

constexpr auto atlas_mapping(User *) {
    return atlas::make_table<User>(
        "users", atlas::make_column("id", &User::id, atlas::primary_key(), atlas::generated()),
        atlas::make_column("name", &User::name), atlas::make_column("email", &User::email));
}

} // namespace session_fixture

namespace session_integration_fixture {

struct User {
    std::int64_t id{};
    std::string name{};
    std::optional<std::string> email;
    bool active{};
    std::chrono::system_clock::time_point created_at{};
};

constexpr auto atlas_mapping(User *) {
    return atlas::make_table<User>(
        "atlas_phase1_users",
        atlas::make_column("id", &User::id, atlas::primary_key(), atlas::generated()),
        atlas::make_column("name", &User::name), atlas::make_column("email", &User::email, atlas::unique()),
        atlas::make_column("active", &User::active), atlas::make_column("created_at", &User::created_at));
}

// The table name is a reserved word: unquoted, PostgreSQL rejects the INSERT and
// reads the SELECT source as current_user.
struct Account {
    std::int64_t id{};
    std::string name{};
};

constexpr auto atlas_mapping(Account *) {
    return atlas::make_table<Account>(
        "user", atlas::make_column("id", &Account::id, atlas::primary_key(), atlas::generated()),
        atlas::make_column("Name", &Account::name));
}

struct Measurement {
    std::int64_t id{};
    double value{};
};

constexpr auto atlas_mapping(Measurement *) {
    return atlas::make_table<Measurement>("atlas_phase2_measurements",
                                          atlas::make_column("id", &Measurement::id, atlas::primary_key()),
                                          atlas::make_column("value", &Measurement::value));
}

// Tables come from the mapping's own DDL, so these tests also prove that the
// DDL and the CRUD statements agree with each other.
template<typename Entity>
[[nodiscard]] auto prepare_table(atlas::pool &pool) -> asio::awaitable<bool> {
    constexpr std::span<const char *const> no_parameters{};
    constexpr auto mapping = atlas::mapping_of<Entity>();
    auto dropped =
        co_await pool.execute("DROP TABLE IF EXISTS \"" + std::string{mapping.name} + "\"", no_parameters);
    if (!dropped) {
        co_return false;
    }
    auto created = co_await pool.execute(atlas::create_table_sql(mapping), no_parameters);
    co_return created.has_value();
}

[[nodiscard]] auto pool_configuration(std::string url) -> atlas::pool_config {
    atlas::pool_config configuration;
    configuration.url = std::move(url);
    configuration.max_size = 2;
    configuration.timeout = 5s;
    return configuration;
}

} // namespace session_integration_fixture

ut::suite<"runtime/session"> session_suite = [] {
    using namespace ut;
    using session_fixture::User;

    "database and session do not carry the schema in their types"_test = [] {
        boost::asio::io_context context;
        atlas::pool pool{context.get_executor(), atlas::pool_config{.url = "host=invalid", .max_size = 0}};
        atlas::database database{pool};
        atlas::session session{database};

        static_assert(std::is_same_v<decltype(database), atlas::database>);
        static_assert(std::is_same_v<decltype(session), atlas::session>);
        expect(true);
    };

    "session exposes expected-based asynchronous CRUD"_test = [] {
        boost::asio::io_context context;
        atlas::pool pool{context.get_executor(), atlas::pool_config{.url = "host=invalid", .max_size = 0}};
        atlas::database database{pool};
        atlas::session session{database};
        User user{0, "Diego", std::nullopt};

        static_assert(std::is_same_v<decltype(session.insert(user)), atlas::pg_awaitable<User>>);
        static_assert(std::is_same_v<decltype(session.find<User>(std::int64_t{1})),
                                     atlas::pg_awaitable<std::optional<User>>>);
        static_assert(std::is_same_v<decltype(session.get<User>(std::int64_t{1})), atlas::pg_awaitable<User>>);
        static_assert(std::is_same_v<decltype(session.update(user)), atlas::pg_awaitable<void>>);
        static_assert(std::is_same_v<decltype(session.remove<User>(std::int64_t{1})), atlas::pg_awaitable<bool>>);
        static_assert(std::is_same_v<decltype(session.remove(user)), atlas::pg_awaitable<bool>>);
        static_assert(std::is_same_v<decltype(session.transaction()), atlas::pg_awaitable<atlas::session_transaction>>);
        expect(true);
    };
};

ut::suite<"runtime/session/failure"> session_failure_suite = [] {
    using namespace ut;

    "a transaction that fails to start leaves the session usable"_test = [] {
        asio::io_context context;
        atlas::pool pool{context.get_executor(), atlas::pool_config{.url = "host='unterminated", .max_size = 1}};
        atlas::database database{pool};
        atlas::session session{database};

        const auto completed = atlas_test::run_on(context, [&]() -> asio::awaitable<bool> {
            for (int attempt = 0; attempt < 2; ++attempt) {
                auto transaction = co_await session.transaction();
                expect(!transaction.has_value() >> fatal);
                expect(transaction.error().code == atlas::pg::errc::invalid_argument);
            }
            co_return true;
        }());

        expect(completed);
    };
};

ut::suite<"runtime/session/integration"> session_integration_suite = [] {
    using namespace ut;
    using session_integration_fixture::User;

    const auto connection = atlas_test::conninfo();
    if (!connection) {
        skip / "requires a live server via ATLAS_TEST_CONNINFO"_test = [] {};
        return;
    }

    "the public session performs the complete entity CRUD slice"_test = [&connection] {
        asio::io_context context;
        atlas::pool pool{context.get_executor(), session_integration_fixture::pool_configuration(*connection)};
        atlas::database database{pool};
        atlas::session session{database};

        const auto completed = atlas_test::run_on(context, [&]() -> asio::awaitable<bool> {
            expect(co_await session_integration_fixture::prepare_table<User>(pool));

            const std::string injection_payload{"Robert'); DROP TABLE atlas_phase1_users; --"};
            auto inserted = co_await session.insert(User{0, injection_payload, std::nullopt, true, {}});
            expect(inserted.has_value() >> fatal);
            expect(inserted->id > 0);
            expect(inserted->name == injection_payload);
            expect(!inserted->email.has_value());

            auto found = co_await session.find<User>(inserted->id);
            expect(found.has_value() >> fatal);
            expect(found->has_value() >> fatal);
            expect((*found)->name == injection_payload);

            inserted->name = "José Diego";
            inserted->email = "diego@example.com";
            expect((co_await session.update(*inserted)).has_value());

            auto loaded = co_await session.get<User>(inserted->id);
            expect(loaded.has_value() >> fatal);
            expect(loaded->name == "José Diego");
            expect(loaded->email == std::optional<std::string>{"diego@example.com"});

            auto removed = co_await session.remove(*loaded);
            expect(removed.has_value());
            expect(*removed);
            auto missing = co_await session.get<User>(loaded->id);
            expect(!missing.has_value());
            expect(missing.error().code == atlas::pg::errc::not_found);
            co_return true;
        }());

        expect(completed);
    };

    "an uncommitted typed transaction rolls back and pins session access"_test = [&connection] {
        asio::io_context context;
        atlas::pool pool{context.get_executor(), session_integration_fixture::pool_configuration(*connection)};
        atlas::database database{pool};
        atlas::session session{database};

        const auto completed = atlas_test::run_on(context, [&]() -> asio::awaitable<bool> {
            expect(co_await session_integration_fixture::prepare_table<User>(pool));
            std::int64_t inserted_id = 0;
            {
                auto transaction = co_await session.transaction();
                expect(transaction.has_value() >> fatal);

                auto inserted = co_await transaction->insert(User{0, "temporary", std::nullopt, true, {}});
                expect(inserted.has_value() >> fatal);
                inserted_id = inserted->id;

                auto wrong_connection = co_await session.find<User>(inserted_id);
                expect(!wrong_connection.has_value());
                expect(wrong_connection.error().code == atlas::pg::errc::invalid_state);
            }

            co_await atlas_test::sleep_for(20ms);
            auto missing = co_await session.find<User>(inserted_id);
            expect(missing.has_value() >> fatal);
            expect(!missing->has_value());
            co_return true;
        }());

        expect(completed);
    };

    "a table named with a reserved word supports the full CRUD slice"_test = [&connection] {
        using session_integration_fixture::Account;
        asio::io_context context;
        atlas::pool pool{context.get_executor(), session_integration_fixture::pool_configuration(*connection)};
        atlas::database database{pool};
        atlas::session session{database};

        const auto completed = atlas_test::run_on(context, [&]() -> asio::awaitable<bool> {
            expect((co_await session_integration_fixture::prepare_table<Account>(pool)) >> fatal);

            auto inserted = co_await session.insert(Account{0, "Diego"});
            expect(inserted.has_value() >> fatal);
            inserted->name = "José Diego";
            expect((co_await session.update(*inserted)).has_value());

            auto loaded = co_await session.get<Account>(inserted->id);
            expect(loaded.has_value() >> fatal);
            expect(loaded->name == "José Diego");
            auto removed = co_await session.remove(*loaded);
            expect(removed.has_value() >> fatal);
            expect(*removed);
            co_return true;
        }());

        expect(completed);
    };

    "updating another field preserves a timestamp's microseconds"_test = [&connection] {
        asio::io_context context;
        atlas::pool pool{context.get_executor(), session_integration_fixture::pool_configuration(*connection)};
        atlas::database database{pool};
        atlas::session session{database};

        const auto completed = atlas_test::run_on(context, [&]() -> asio::awaitable<bool> {
            constexpr std::span<const char *const> no_parameters{};
            expect((co_await session_integration_fixture::prepare_table<User>(pool)) >> fatal);
            auto seeded = co_await pool.execute("INSERT INTO atlas_phase1_users (name, active, created_at) "
                                                "VALUES ('a', true, '2026-01-01 00:00:00.123456+00')",
                                                no_parameters);
            expect(seeded.has_value() >> fatal);

            auto user = co_await session.get<User>(1);
            expect(user.has_value() >> fatal);
            user->name = "b";
            expect((co_await session.update(*user)).has_value() >> fatal);

            auto microseconds = co_await pool.execute(
                "SELECT extract(microseconds FROM created_at)::int FROM atlas_phase1_users", no_parameters);
            expect(microseconds.has_value() >> fatal);
            expect(microseconds->get(0, 0).value() == std::optional<std::string_view>{"123456"});
            co_return true;
        }());

        expect(completed);
    };

    "concurrent transaction requests on one session admit exactly one"_test = [&connection] {
        using namespace asio::experimental::awaitable_operators;
        asio::io_context context;
        atlas::pool pool{context.get_executor(), session_integration_fixture::pool_configuration(*connection)};
        atlas::database database{pool};
        atlas::session session{database};

        const auto completed = atlas_test::run_on(context, [&]() -> asio::awaitable<bool> {
            auto attempt = [&]() -> asio::awaitable<bool> {
                auto transaction = co_await session.transaction();
                if (!transaction) {
                    expect(transaction.error().code == atlas::pg::errc::invalid_state);
                    co_return false;
                }
                co_await atlas_test::sleep_for(20ms);
                expect((co_await transaction->rollback()).has_value());
                co_return true;
            };
            const auto [first, second] = co_await (attempt() && attempt());
            expect(first != second);

            // The session is free again once the admitted transaction ends.
            auto next = co_await session.transaction();
            expect(next.has_value());
            co_return true;
        }());

        expect(completed);
    };

    "CRUD and typed queries reuse their prepared statements"_test = [&connection] {
        asio::io_context context;
        auto configuration = session_integration_fixture::pool_configuration(*connection);
        configuration.max_size = 1;
        atlas::pool pool{context.get_executor(), configuration};
        atlas::database database{pool};
        atlas::session session{database};

        const auto completed = atlas_test::run_on(context, [&]() -> asio::awaitable<bool> {
            expect((co_await session_integration_fixture::prepare_table<User>(pool)) >> fatal);

            // Values differ between rounds. update<User>() and remove<User>() prepare
            // nothing, which leaves insert, find, update, select and remove.
            auto use_everything = [](auto &handle, std::size_t round) -> asio::awaitable<bool> {
                const auto name = "user " + std::to_string(round);
                auto user = co_await handle.insert(User{0, name, std::nullopt, true, {}});
                if (!user) {
                    co_return false;
                }
                const bool found = (co_await handle.template find<User>(user->id)).has_value();
                const bool updated = (co_await handle.update(*user)).has_value();
                const bool selected = (co_await handle.template select<User>()
                                           .where(atlas::col(&User::name) == name)
                                           .limit(round + 1)
                                           .offset(round)
                                           .all())
                                          .has_value();
                const bool changed = (co_await handle.template update<User>()
                                          .set(&User::active, false)
                                          .where(atlas::col(&User::name) == name)
                                          .execute())
                                         .has_value();
                const bool removed = (co_await handle.remove(*user)).has_value();
                const bool cleared =
                    (co_await handle.template remove<User>().where(atlas::col(&User::name) == name).execute())
                        .has_value();
                co_return found && updated && selected && changed && removed && cleared;
            };
            auto statement_count = [&]() -> asio::awaitable<std::string> {
                auto count = co_await pool.execute("SELECT count(*) FROM pg_prepared_statements",
                                                   std::span<const char *const>{});
                co_return count ? std::string{count->get(0, 0).value().value()} : count.error().message;
            };

            expect(co_await use_everything(session, 0));
            expect((co_await statement_count()) == "5");
            expect(co_await use_everything(session, 1));
            {
                auto transaction = co_await session.transaction();
                expect(transaction.has_value() >> fatal);
                expect(co_await use_everything(*transaction, 2));
                expect((co_await transaction->commit()).has_value());
            }
            expect((co_await statement_count()) == "5");
            co_return true;
        }());

        expect(completed);
    };

    // A statement prepared for the old type would round 0.1 to a real, and
    // PostgreSQL reports no error for that.
    "writes keep their exact values after a column changes type"_test = [&connection] {
        using session_integration_fixture::Measurement;
        asio::io_context context;
        auto configuration = session_integration_fixture::pool_configuration(*connection);
        configuration.max_size = 1;
        atlas::pool pool{context.get_executor(), configuration};
        atlas::database database{pool};
        atlas::session session{database};

        const auto completed = atlas_test::run_on(context, [&]() -> asio::awaitable<bool> {
            constexpr std::span<const char *const> no_parameters{};
            auto alter = [&](std::string type) -> asio::awaitable<bool> {
                auto altered = co_await pool.execute(
                    "ALTER TABLE atlas_phase2_measurements ALTER value TYPE " + type, no_parameters);
                co_return altered.has_value();
            };
            auto set_value = [&](double value) {
                return session.update<Measurement>()
                    .set(&Measurement::value, value)
                    .where(atlas::col(&Measurement::id) == 2)
                    .execute();
            };
            auto remove_value = [&](double value) {
                return session.remove<Measurement>().where(atlas::col(&Measurement::value) == value).execute();
            };
            expect((co_await session_integration_fixture::prepare_table<Measurement>(pool)) >> fatal);
            expect((co_await alter("real")) >> fatal);
            expect((co_await session.insert(Measurement{1, 0.5})).has_value());
            expect((co_await session.insert(Measurement{2, 0.5})).has_value());
            expect((co_await session.update(Measurement{1, 0.5})).has_value());
            expect((co_await set_value(0.5)).has_value());
            expect((co_await remove_value(0.25)).has_value());
            expect((co_await alter("double precision")) >> fatal);

            expect((co_await session.update(Measurement{1, 0.1})).has_value());
            expect((co_await set_value(0.1)).has_value());

            auto by_entity = co_await session.get<Measurement>(1);
            auto by_filter = co_await session.get<Measurement>(2);
            expect((by_entity.has_value() && by_filter.has_value()) >> fatal);
            // Compared as bool: boost.ut allows doubles a tolerance.
            const bool entity_is_exact = by_entity->value == 0.1;
            const bool filter_is_exact = by_filter->value == 0.1;
            expect(entity_is_exact);
            expect(filter_is_exact);
            auto exact = co_await pool.execute("INSERT INTO atlas_phase2_measurements VALUES (3, 0.1)", no_parameters);
            expect(exact.has_value());
            auto removed = co_await remove_value(0.1);
            expect(removed.has_value() >> fatal);
            expect(*removed == 3_ull);
            co_return true;
        }());

        expect(completed);
    };

    "a constraint violation names the offending constraint"_test = [&connection] {
        asio::io_context context;
        atlas::pool pool{context.get_executor(), session_integration_fixture::pool_configuration(*connection)};
        atlas::database database{pool};
        atlas::session session{database};

        const auto completed = atlas_test::run_on(context, [&]() -> asio::awaitable<bool> {
            expect((co_await session_integration_fixture::prepare_table<User>(pool)) >> fatal);
            const User user{0, "Diego", "diego@example.com", true, {}};
            expect((co_await session.insert(user)).has_value() >> fatal);

            auto duplicate = co_await session.insert(user);

            expect(!duplicate.has_value() >> fatal);
            expect(duplicate.error().code == atlas::pg::errc::unique_violation);
            expect(duplicate.error().table_name == "atlas_phase1_users");
            expect(duplicate.error().constraint_name == "atlas_phase1_users_email_key");
            expect(duplicate.error().detail == "Key (email)=(diego@example.com) already exists.");
            co_return true;
        }());

        expect(completed);
    };

    "only a committed session transaction persists its writes"_test = [&connection] {
        asio::io_context context;
        atlas::pool pool{context.get_executor(), session_integration_fixture::pool_configuration(*connection)};
        atlas::database database{pool};
        atlas::session session{database};

        const auto completed = atlas_test::run_on(context, [&]() -> asio::awaitable<bool> {
            expect((co_await session_integration_fixture::prepare_table<User>(pool)) >> fatal);

            auto discarded = co_await session.transaction();
            expect(discarded.has_value() >> fatal);
            auto dropped = co_await discarded->insert(User{0, "dropped", std::nullopt, true, {}});
            expect(dropped.has_value() >> fatal);
            expect((co_await discarded->rollback()).has_value() >> fatal);

            auto kept = co_await session.transaction();
            expect(kept.has_value() >> fatal);
            auto saved = co_await kept->insert(User{0, "saved", std::nullopt, true, {}});
            expect(saved.has_value() >> fatal);
            expect((co_await kept->commit()).has_value() >> fatal);

            auto missing = co_await session.find<User>(dropped->id);
            expect(missing.has_value() >> fatal);
            expect(!missing->has_value());
            expect((co_await session.get<User>(saved->id)).has_value());
            co_return true;
        }());

        expect(completed);
    };

    "a nested transaction is rejected without disturbing the outer one"_test = [&connection] {
        asio::io_context context;
        atlas::pool pool{context.get_executor(), session_integration_fixture::pool_configuration(*connection)};
        atlas::database database{pool};
        atlas::session session{database};

        const auto completed = atlas_test::run_on(context, [&]() -> asio::awaitable<bool> {
            expect((co_await session_integration_fixture::prepare_table<User>(pool)) >> fatal);
            auto outer = co_await session.transaction();
            expect(outer.has_value() >> fatal);

            auto nested = co_await session.transaction();
            expect(!nested.has_value() >> fatal);
            expect(nested.error().code == atlas::pg::errc::invalid_state);

            expect((co_await outer->insert(User{0, "outer", std::nullopt, true, {}})).has_value());
            expect((co_await outer->commit()).has_value());
            co_return true;
        }());

        expect(completed);
    };
};
