#include <boost/ut.hpp>

#include "atlas/runtime/crud.hpp"

#include <cstdint>
#include <expected>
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

struct Ticket {
    std::int32_t id{};
};

constexpr auto atlas_mapping(Ticket *) {
    return atlas::make_table<Ticket>("tickets", atlas::make_column("id", &Ticket::id, atlas::primary_key()));
}

// A key that can hold a value that cannot be encoded.
struct Code {
    std::int32_t value{};
};

// The key comes after one column and before another.
struct Event {
    std::string title{};
    Code code{};
    std::string place{};
};

constexpr auto atlas_mapping(Event *) {
    return atlas::make_table<Event>("events", atlas::make_column("title", &Event::title),
                                    atlas::make_column("code", &Event::code, atlas::primary_key()),
                                    atlas::make_column("place", &Event::place));
}

} // namespace crud_fixture

template <>
struct atlas::postgres_codec<crud_fixture::Code> {
    [[nodiscard]] static auto encode(const crud_fixture::Code &code)
        -> std::expected<std::optional<std::string>, pg::error> {
        if (code.value < 0) {
            return std::unexpected(pg::error{"a code must not be negative", pg::errc::invalid_argument});
        }
        return std::optional<std::string>{std::to_string(code.value)};
    }
};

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
        expect(command->parameters == atlas::sql_parameters{{"42"}});
    };

    "update excludes generated and primary-key columns"_test = [] {
        const User user{42, "José Diego", std::string{"diego@example.com"}, false};
        const auto command = atlas::detail::make_update_command(user);

        expect(command.has_value() >> fatal);
        expect(command->sql ==
               R"(UPDATE "users" SET "name" = $1, "email" = $2, "active" = $3 WHERE "id" = $4 RETURNING "id", "name", "email", "active")");
        expect(command->parameters == atlas::sql_parameters{
                                          {"José Diego"}, {"diego@example.com"}, {"f"}, {"42"}});
    };

    "update keeps the key last in the parameters wherever its column is"_test = [] {
        const auto command = atlas::detail::make_update_command(crud_fixture::Event{"Launch", {7}, "Natal"});

        expect(command.has_value() >> fatal);
        expect(
            command->sql ==
            R"(UPDATE "events" SET "title" = $1, "place" = $2 WHERE "code" = $3 RETURNING "title", "code", "place")");
        expect(command->parameters == atlas::sql_parameters{{"Launch"}, {"Natal"}, {"7"}});
    };

    "update reports the first column whose value cannot be encoded"_test = [] {
        const std::string text_with_nul(1, '\0');
        const auto message = [](const crud_fixture::Event &event) -> std::string {
            const auto command = atlas::detail::make_update_command(event);
            return command ? "no error" : command.error().message;
        };
        const std::string text_error = "text parameter contains an embedded NUL byte";
        const std::string key_error = "a code must not be negative";

        expect(message({text_with_nul, {7}, ""}) == text_error);
        expect(message({"", {-1}, ""}) == key_error);
        expect(message({text_with_nul, {-1}, ""}) == text_error) << "a column before the key";
        expect(message({"", {-1}, text_with_nul}) == key_error) << "a column after the key";
    };

    "remove binds the primary key and reports affected rows through RETURNING"_test = [] {
        const auto command = atlas::detail::make_remove_command<User>(std::int64_t{42});

        expect(command.has_value() >> fatal);
        expect(command->sql == R"(DELETE FROM "users" WHERE "id" = $1 RETURNING "id")");
        expect(command->parameters == atlas::sql_parameters{{"42"}});
    };

    "a key outside the mapped type is rejected instead of naming another row"_test = [] {
        using crud_fixture::Ticket;
        constexpr std::int64_t wraps_to_one = (std::int64_t{1} << 32) + 1;

        const auto find = atlas::detail::make_find_command<Ticket>(wraps_to_one);
        const auto remove = atlas::detail::make_remove_command<Ticket>(wraps_to_one);
        const auto negative = atlas::detail::make_find_command<Ticket>(std::uint32_t{4294967295U});

        expect(!find.has_value() >> fatal);
        expect(find.error().code == atlas::pg::errc::invalid_argument);
        expect(!remove.has_value() >> fatal);
        expect(remove.error().code == atlas::pg::errc::invalid_argument);
        expect(!negative.has_value());
    };

    "a key of another integer type is accepted when its value fits"_test = [] {
        const auto command = atlas::detail::make_find_command<crud_fixture::Ticket>(std::uint64_t{42});

        expect(command.has_value() >> fatal);
        expect(command->parameters == atlas::sql_parameters{{"42"}});
    };
};
