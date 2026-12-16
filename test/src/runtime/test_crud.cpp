#include <boost/ut.hpp>

#include "atlas/runtime/crud.hpp"

#include <cstdint>
#include <optional>
#include <string>

namespace ut = boost::ut;

namespace crud_fixture {

struct User {
    std::int64_t id{};
    std::string name{};
    std::optional<std::string> email;
    bool active{};
};

constexpr auto atlas_mapping(User *) {
    return atlas::make_table<User>(
        "users", atlas::make_column("id", &User::id, atlas::primary_key(), atlas::generated()),
        atlas::make_column("name", &User::name), atlas::make_column("email", &User::email, atlas::unique()),
        atlas::make_column("active", &User::active));
}

} // namespace crud_fixture

ut::suite<"runtime/crud"> crud_suite = [] {
    using namespace ut;
    using crud_fixture::User;

    "insert excludes generated columns and returns the complete row"_test = [] {
        const User user{0, "Diego", std::nullopt, true};
        const auto command = atlas::detail::make_insert_command(user);

        expect(command.has_value() >> fatal);
        expect(command->sql ==
               R"(INSERT INTO "users" ("name", "email", "active") VALUES ($1, $2, $3) RETURNING "id", "name", "email", "active")");
        expect(command->parameters.size() == 3_u);
        expect(command->parameters[0] == std::optional<std::string>{"Diego"});
        expect(!command->parameters[1].has_value());
        expect(command->parameters[2] == std::optional<std::string>{"t"});
    };

    "find selects all mapped columns through one primary key"_test = [] {
        const auto command = atlas::detail::make_find_command<User>(std::int64_t{42});

        expect(command.has_value() >> fatal);
        expect(command->sql == R"(SELECT "id", "name", "email", "active" FROM "users" WHERE "id" = $1 LIMIT 2)");
        expect(command->parameters == atlas::detail::owned_parameters{{"42"}});
    };

    "update excludes generated and primary-key columns"_test = [] {
        const User user{42, "José Diego", std::string{"diego@example.com"}, false};
        const auto command = atlas::detail::make_update_command(user);

        expect(command.has_value() >> fatal);
        expect(command->sql ==
               R"(UPDATE "users" SET "name" = $1, "email" = $2, "active" = $3 WHERE "id" = $4 RETURNING 1)");
        expect(command->parameters == atlas::detail::owned_parameters{
                                          {"José Diego"}, {"diego@example.com"}, {"f"}, {"42"}});
    };

    "remove binds the primary key and reports affected rows through RETURNING"_test = [] {
        const auto command = atlas::detail::make_remove_command<User>(std::int64_t{42});

        expect(command.has_value() >> fatal);
        expect(command->sql == R"(DELETE FROM "users" WHERE "id" = $1 RETURNING 1)");
        expect(command->parameters == atlas::detail::owned_parameters{{"42"}});
    };
};
