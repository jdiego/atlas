// Runs the statements of create_schema_sql on a server, and reads back what the
// column defaults stored.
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
#include <vector>

namespace ut = boost::ut;
namespace asio = boost::asio;
using namespace std::chrono_literals;

namespace schema_ddl_fixture {

enum class Level : std::uint8_t { low = 1, high = 200 };

struct Team {
    std::int64_t id{};
    std::optional<std::int64_t> lead_id{};
};

struct Employee {
    std::int64_t id{};
    std::int64_t team_id{};
    std::string name{};
    std::string path{};
    double rate{};
    Level level{};
    bool active{};
    std::vector<std::uint8_t> token{};
};

// Listed before the table it references, and part of a cycle with it.
constexpr auto atlas_mapping(Employee *) {
    using namespace atlas;
    return make_table<Employee>(
        "atlas_ddl_employees", make_column("id", &Employee::id, primary_key(), generated()),
        make_column("team_id", &Employee::team_id, references<Team>(&Team::id)),
        make_column("name", &Employee::name, generated(), default_value("O'Reilly")),
        make_column("path", &Employee::path, generated(), default_value(R"(a\'b)")),
        make_column("rate", &Employee::rate, generated(), default_value(1e-9)),
        make_column("level", &Employee::level, generated(), default_value(Level::high)),
        make_column("active", &Employee::active, generated(), default_value(true)),
        make_column("token", &Employee::token, generated(), default_value(std::vector<std::uint8_t>{0, 255})));
}

constexpr auto atlas_mapping(Team *) {
    using namespace atlas;
    return make_table<Team>("atlas_ddl_teams", make_column("id", &Team::id, primary_key(), generated()),
                            make_column("lead_id", &Team::lead_id, references<Employee>(&Employee::id)));
}

} // namespace schema_ddl_fixture

ut::suite<"runtime/schema_ddl/integration"> runtime_schema_ddl_integration_suite = [] {
    using namespace ut;
    using schema_ddl_fixture::Employee;
    using schema_ddl_fixture::Level;
    using schema_ddl_fixture::Team;

    const auto connection = atlas_test::conninfo();
    if (!connection) {
        skip / "requires a live server via ATLAS_TEST_CONNINFO"_test = [] {};
        return;
    }

    "a schema with a cycle is created and its defaults are stored exactly"_test = [&connection] {
        asio::io_context context;
        atlas::pool pool{context.get_executor(), atlas::pool_config{.url = *connection, .max_size = 1, .timeout = 5s}};
        atlas::database database{pool};
        atlas::session session{database};

        expect(atlas_test::run_on(context, [&]() -> asio::awaitable<bool> {
            constexpr std::span<const char *const> no_parameters{};
            constexpr auto drop = "DROP TABLE IF EXISTS atlas_ddl_employees, atlas_ddl_teams CASCADE";
            expect((co_await pool.execute(drop, no_parameters)).has_value());
            for (const auto &statement : atlas::create_schema_sql(atlas::make_schema<Employee, Team>())) {
                auto created = co_await pool.execute(statement, no_parameters);
                expect(created.has_value() >> fatal) << statement;
            }

            auto team = co_await session.insert(Team{});
            expect(team.has_value() >> fatal);
            auto employee = co_await session.insert(Employee{.team_id = team->id});
            expect(employee.has_value() >> fatal);
            expect(employee->name == "O'Reilly");
            expect(employee->path == R"(a\'b)");
            expect(employee->rate == 1e-9);
            expect(employee->level == Level::high);
            expect(employee->active);
            expect(employee->token == std::vector<std::uint8_t>{0, 255});

            // Both foreign keys exist.
            expect(!(co_await session.insert(Employee{.team_id = -1})).has_value());
            expect(!(co_await session.insert(Team{.lead_id = -1})).has_value());

            expect((co_await pool.execute(drop, no_parameters)).has_value());
            co_return true;
        }()));
    };
};
