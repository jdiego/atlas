#include <boost/ut.hpp>

#include "atlas/atlas.hpp"
#include "../../async/async_test_support.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/io_context.hpp>

#include <chrono>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace ut = boost::ut;
namespace asio = boost::asio;
using namespace std::chrono_literals;

namespace select_fixture {

struct Person {
    std::int64_t id{};
    std::string name{};
    std::int32_t age{};
    std::optional<std::string> email{};
};

constexpr auto atlas_mapping(Person *) {
    return atlas::make_table<Person>(
        "atlas_phase2_people", atlas::make_column("id", &Person::id, atlas::primary_key(), atlas::generated()),
        atlas::make_column("name", &Person::name), atlas::make_column("age", &Person::age),
        atlas::make_column("email", &Person::email));
}

// Reads the text column of the same table as an integer, so a row whose name is
// not a number cannot be decoded.
struct NumberedPerson {
    std::int64_t id{};
    std::int32_t name{};
};

constexpr auto atlas_mapping(NumberedPerson *) {
    return atlas::make_table<NumberedPerson>(
        "atlas_phase2_people", atlas::make_column("id", &NumberedPerson::id, atlas::primary_key(), atlas::generated()),
        atlas::make_column("name", &NumberedPerson::name));
}

[[nodiscard]] auto names(const std::vector<Person> &people) -> std::vector<std::string> {
    std::vector<std::string> result;
    for (const auto &person : people) {
        result.push_back(person.name);
    }
    return result;
}

[[nodiscard]] auto pool_configuration(std::string url) -> atlas::pool_config {
    atlas::pool_config configuration;
    configuration.url = std::move(url);
    configuration.max_size = 2;
    configuration.timeout = 5s;
    return configuration;
}

// Recreates the table from the mapping's DDL and fills it with `people`.
[[nodiscard]] auto seed(atlas::pool &pool, atlas::session &session, std::vector<Person> people)
    -> asio::awaitable<bool> {
    constexpr std::span<const char *const> no_parameters{};
    if (!(co_await pool.execute("DROP TABLE IF EXISTS atlas_phase2_people", no_parameters))) {
        co_return false;
    }
    if (!(co_await pool.execute(atlas::create_table_sql(atlas::mapping_of<Person>()), no_parameters))) {
        co_return false;
    }
    for (const auto &person : people) {
        if (!(co_await session.insert(person))) {
            co_return false;
        }
    }
    co_return true;
}

[[nodiscard]] auto default_people() -> std::vector<Person> {
    return {{0, "Ana", 30, "ana@x"}, {0, "Bia", 25, std::nullopt}, {0, "Caio", 30, std::nullopt}};
}

// Runs `body(session)` against a freshly seeded table.
template<typename Body>
[[nodiscard]] auto run_seeded(const std::string &connection, std::vector<Person> people, Body body) -> bool {
    asio::io_context context;
    atlas::pool pool{context.get_executor(), pool_configuration(connection)};
    atlas::database database{pool};
    atlas::session session{database};

    return atlas_test::run_on(context, [&]() -> asio::awaitable<bool> {
        if (!(co_await seed(pool, session, std::move(people)))) {
            co_return false;
        }
        co_await body(session);
        co_return true;
    }());
}

// Stands in for a session: keeps the command each terminal asks it to run.
struct recording_owner {
    std::string sql;
    atlas::sql_parameters parameters;

    auto select() {
        auto query = atlas::select_all<Person>();
        return atlas::entity_select<Person, recording_owner, decltype(query)>{*this, std::move(query)};
    }

    auto run(std::expected<atlas::sql_command, atlas::pg::error> command, atlas::detail::statement_reuse)
        -> atlas::pg_awaitable<atlas::pg::result> {
        sql = command ? command->sql : command.error().message;
        parameters = command ? command->parameters : atlas::sql_parameters{};
        return never_awaited();
    }

    // Whether the last command limits its rows to `count`.
    [[nodiscard]] auto read_at_most(std::string_view count) const -> bool {
        return sql.ends_with(" LIMIT $1") && parameters == atlas::sql_parameters{std::string{count}};
    }

private:
    static auto never_awaited() -> atlas::pg_awaitable<atlas::pg::result> {
        co_return std::unexpected(atlas::pg::error{"not awaited", atlas::pg::errc::invalid_state});
    }
};

} // namespace select_fixture

ut::suite<"runtime/select"> runtime_select_suite = [] {
    using namespace ut;
    using select_fixture::Person;

    "queries expose expected-based asynchronous terminals"_test = [] {
        asio::io_context context;
        atlas::pool pool{context.get_executor(), atlas::pool_config{.url = "host=invalid", .max_size = 0}};
        atlas::database database{pool};
        atlas::session session{database};

        static_assert(std::is_same_v<decltype(session.select<Person>().all()), atlas::pg_awaitable<std::vector<Person>>>);
        static_assert(
            std::is_same_v<decltype(session.select<Person>().first()), atlas::pg_awaitable<std::optional<Person>>>);
        static_assert(std::is_same_v<decltype(session.select<Person>().one()), atlas::pg_awaitable<Person>>);
        expect(true);
    };

    "first and one read no more rows than they need"_test = [] {
        select_fixture::recording_owner owner;

        (void)owner.select().all();
        expect(!owner.sql.contains("LIMIT")) << owner.sql;
        (void)owner.select().first();
        expect(owner.read_at_most("1")) << owner.sql;
        (void)owner.select().one();
        expect(owner.read_at_most("2")) << owner.sql;
        (void)owner.select().limit(20).one();
        expect(owner.read_at_most("2")) << owner.sql;
        (void)owner.select().limit(1).one();
        expect(owner.read_at_most("1")) << owner.sql;
    };

    "order_by accepts a column with its direction"_test = [] {
        select_fixture::recording_owner owner;

        (void)owner.select().order_by(atlas::col(&Person::name).desc()).order_by(atlas::col(&Person::id)).all();
        expect(owner.sql.ends_with(R"(ORDER BY a."name" DESC, a."id" ASC)")) << owner.sql;
    };
};

ut::suite<"runtime/select/integration"> runtime_select_integration_suite = [] {
    using namespace ut;
    using select_fixture::default_people;
    using select_fixture::names;
    using select_fixture::Person;
    using select_fixture::run_seeded;
    namespace pg = atlas::pg;

    const auto connection = atlas_test::conninfo();
    if (!connection) {
        skip / "requires a live server via ATLAS_TEST_CONNINFO"_test = [] {};
        return;
    }

    "all returns every match in order"_test = [&connection] {
        expect(run_seeded(*connection, default_people(), [](atlas::session &db) -> asio::awaitable<void> {
            auto adults = co_await db.select<Person>().where(atlas::eq(&Person::age, 30)).order_by(&Person::name).all();
            expect(adults.has_value() >> fatal);
            expect(names(*adults) == std::vector<std::string>{"Ana", "Caio"});
            expect((*adults)[0].email == std::optional<std::string>{"ana@x"});
            expect(!(*adults)[1].email.has_value());

            auto nobody = co_await db.select<Person>().where(atlas::gt(&Person::age, 99)).all();
            expect(nobody.has_value() >> fatal);
            expect(nobody->empty());

            auto page = co_await db.select<Person>().order_by(&Person::name, false).limit(1).offset(1).all();
            expect(page.has_value() >> fatal);
            expect(names(*page) == std::vector<std::string>{"Bia"});
        }));
    };

    "repeated where calls narrow the result"_test = [&connection] {
        expect(run_seeded(*connection, default_people(), [](atlas::session &db) -> asio::awaitable<void> {
            auto people = co_await db.select<Person>()
                              .where(atlas::eq(&Person::age, 30))
                              .where(atlas::is_null(&Person::email))
                              .all();
            expect(people.has_value() >> fatal);
            expect(names(*people) == std::vector<std::string>{"Caio"});
        }));
    };

    "first returns at most one row"_test = [&connection] {
        expect(run_seeded(*connection, default_people(), [](atlas::session &db) -> asio::awaitable<void> {
            auto youngest = co_await db.select<Person>().order_by(&Person::age).first();
            expect(youngest.has_value() >> fatal);
            expect(youngest->has_value() >> fatal);
            expect((*youngest)->name == "Bia");

            auto none = co_await db.select<Person>().where(atlas::gt(&Person::age, 99)).first();
            expect(none.has_value() >> fatal);
            expect(!none->has_value());

            auto limited = co_await db.select<Person>().limit(0).first();
            expect(limited.has_value() >> fatal);
            expect(!limited->has_value());
        }));
    };

    "one requires exactly one match"_test = [&connection] {
        expect(run_seeded(*connection, default_people(), [](atlas::session &db) -> asio::awaitable<void> {
            auto bia = co_await db.select<Person>().where(atlas::eq(&Person::name, std::string{"Bia"})).one();
            expect(bia.has_value() >> fatal);
            expect(bia->age == 25);
            expect(!bia->email.has_value());

            auto missing = co_await db.select<Person>().where(atlas::eq(&Person::age, 99)).one();
            expect(!missing.has_value() >> fatal);
            expect(missing.error().code == pg::errc::not_found);

            auto several = co_await db.select<Person>().where(atlas::eq(&Person::age, 30)).one();
            expect(!several.has_value() >> fatal);
            expect(several.error().code == pg::errc::multiple_rows);
        }));
    };

    "a predicate payload stays a value"_test = [&connection] {
        expect(run_seeded(*connection, default_people(), [](atlas::session &db) -> asio::awaitable<void> {
            auto people =
                co_await db.select<Person>().where(atlas::eq(&Person::name, std::string{"x' OR '1'='1"})).all();
            expect(people.has_value() >> fatal);
            expect(people->empty());
        }));
    };

    "a stored awaitable outlives its builder"_test = [&connection] {
        expect(run_seeded(*connection, default_people(), [](atlas::session &db) -> asio::awaitable<void> {
            auto pending =
                db.select<Person>().where(atlas::ne(&Person::name, std::string(64, 'x'))).order_by(&Person::name).all();
            auto people = co_await std::move(pending);
            expect(people.has_value() >> fatal);
            expect(people->size() == 3_u);
        }));
    };

    "an unencodable value leaves the session usable"_test = [&connection] {
        expect(run_seeded(*connection, default_people(), [](atlas::session &db) -> asio::awaitable<void> {
            auto rejected =
                co_await db.select<Person>().where(atlas::eq(&Person::name, std::string{"a\0b", 3})).all();
            expect(!rejected.has_value() >> fatal);
            expect(rejected.error().code == pg::errc::invalid_argument);

            auto people = co_await db.select<Person>().all();
            expect(people.has_value() >> fatal);
            expect(people->size() == 3_u);
        }));
    };

    "one undecodable row fails the whole read"_test = [&connection] {
        std::vector<Person> people{{0, "1", 1, std::nullopt}, {0, "oops", 2, std::nullopt}, {0, "3", 3, std::nullopt}};
        expect(run_seeded(*connection, std::move(people), [](atlas::session &db) -> asio::awaitable<void> {
            using select_fixture::NumberedPerson;
            auto numbered = co_await db.select<NumberedPerson>().order_by(&NumberedPerson::id).all();
            expect(!numbered.has_value() >> fatal);
            expect(numbered.error().code == pg::errc::decoding_failure);
        }));
    };

    "queries see their own transaction"_test = [&connection] {
        expect(run_seeded(*connection, default_people(), [](atlas::session &db) -> asio::awaitable<void> {
            auto transaction = co_await db.transaction();
            expect(transaction.has_value() >> fatal);
            expect((co_await transaction->insert(Person{0, "Davi", 40, std::nullopt})).has_value() >> fatal);

            auto davi = co_await transaction->select<Person>().where(atlas::eq(&Person::age, 40)).one();
            expect(davi.has_value() >> fatal);
            expect(davi->name == "Davi");
            auto everyone = co_await transaction->select<Person>().all();
            expect(everyone.has_value() >> fatal);
            expect(everyone->size() == 4_u);
            auto oldest = co_await transaction->select<Person>().order_by(&Person::age, false).first();
            expect(oldest.has_value() >> fatal);
            expect(oldest->has_value() >> fatal);
            expect((*oldest)->name == "Davi");

            expect((co_await transaction->rollback()).has_value());
            auto after = co_await db.select<Person>().all();
            expect(after.has_value() >> fatal);
            expect(after->size() == 3_u);
        }));
    };

    "the session refuses queries during a transaction"_test = [&connection] {
        expect(run_seeded(*connection, default_people(), [](atlas::session &db) -> asio::awaitable<void> {
            auto transaction = co_await db.transaction();
            expect(transaction.has_value() >> fatal);

            auto refused = co_await db.select<Person>().all();
            expect(!refused.has_value() >> fatal);
            expect(refused.error().code == pg::errc::invalid_state);
        }));
    };
};
