// The names that generate_migration() gives to constraints (SPEC-0010, rule 30). The
// long names here are the ones PostgreSQL 18 chose for the same tables.
#include <boost/ut.hpp>

#include "atlas/migrate/generate.hpp"

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ut = boost::ut;

namespace constraint_names_fixture {

using atlas::migrate::column;
using atlas::migrate::foreign_key_constraint;
using atlas::migrate::renames;
using atlas::migrate::schema;
using atlas::migrate::table;
using atlas::migrate::table_name;

[[nodiscard]] auto repeated(std::string_view text, std::size_t count) -> std::string {
    std::string result;
    while (count-- > 0) {
        result += text;
    }
    return result;
}

// A table in schema app with integer columns.
[[nodiscard]] auto table_with(std::string name, const std::vector<std::string> &columns) -> table {
    table result{.name = {.schema = "app", .name = std::move(name)}};
    for (const auto &column : columns) {
        result.columns.push_back({.name = column, .type = "integer", .not_null = true});
    }
    return result;
}

[[nodiscard]] auto reference(std::string column, table_name table, std::string referenced) -> foreign_key_constraint {
    return {.columns = {std::move(column)},
            .referenced_table = std::move(table),
            .referenced_columns = {std::move(referenced)}};
}

// The tables of `to` after the migration, sorted by name.
[[nodiscard]] auto migrated(const schema &from, const schema &to, const renames &declared = {}) -> std::vector<table> {
    using namespace ut;
    auto result = atlas::migrate::generate_migration(from, to, declared);
    expect(eq(result ? std::string{} : result.error().message, std::string{}));
    expect(result.has_value() >> fatal);
    expect((result->contents.tables.size() == to.tables.size()) >> fatal);
    return std::move(result->contents.tables);
}

struct chosen_names {
    std::string primary_key;
    std::string unique;
    std::string foreign_key;
};

// The names in a new table whose unique and foreign key columns are those given.
[[nodiscard]] auto names_for(const std::string &table, const std::string &unique, const std::string &foreign_key)
    -> chosen_names {
    auto source = table_with(table, {"id", unique, foreign_key});
    source.primary_key = {{.columns = {"id"}}};
    source.unique = {{.columns = {unique}}};
    source.foreign_keys = {reference(foreign_key, source.name, "id")};
    const auto result = migrated({}, {.tables = {source}}).at(0);
    return {.primary_key = result.primary_key->name,
            .unique = result.unique.at(0).name,
            .foreign_key = result.foreign_keys.at(0).name};
}

} // namespace constraint_names_fixture

ut::suite<"migrate/constraint_names"> migrate_constraint_names_suite = [] {
    using namespace ut;
    using namespace constraint_names_fixture;

    "a new constraint is named after its table and column"_test = [] {
        const auto names = names_for("users", "email", "parent_id");
        expect(eq(names.primary_key, std::string{"users_pkey"}));
        expect(eq(names.unique, std::string{"users_email_key"}));
        expect(eq(names.foreign_key, std::string{"users_parent_id_fkey"}));
    };

    "a long name is cut where PostgreSQL cuts it"_test = [] {
        const auto t = [](std::size_t count) { return repeated("t", count); };
        const auto c = [](std::size_t count) { return repeated("c", count); };

        auto names = names_for(t(63), "z", "y");
        expect(eq(names.primary_key, t(58) + "_pkey"));
        expect(eq(names.unique, t(57) + "_z_key"));
        expect(eq(names.foreign_key, t(56) + "_y_fkey"));

        names = names_for("t", c(62) + "z", c(62) + "y");
        expect(eq(names.unique, "t_" + c(57) + "_key"));
        expect(eq(names.foreign_key, "t_" + c(56) + "_fkey"));

        names = names_for(t(63), c(62) + "z", c(62) + "y");
        expect(eq(names.unique, t(29) + "_" + c(29) + "_key"));
        expect(eq(names.foreign_key, t(29) + "_" + c(28) + "_fkey"));

        names = names_for(t(30), c(27) + "z", c(27) + "y");
        expect(eq(names.unique, t(30) + "_" + c(27) + "z_key"));
        expect(eq(names.foreign_key, t(29) + "_" + c(27) + "y_fkey"));
    };

    "a cut never splits a character"_test = [] {
        const auto two = [](std::size_t count) { return repeated("\xC3\xA9", count); };
        const auto three = [](std::size_t count) { return repeated("\xE2\x82\xAC", count); };
        const auto four = [](std::size_t count) { return repeated("\xF0\x9F\x98\x80", count); };

        auto names = names_for(two(31), repeated("c", 19) + "z", repeated("c", 19) + "y");
        expect(eq(names.primary_key, two(29) + "_pkey"));
        expect(eq(names.unique, two(19) + "_" + repeated("c", 19) + "z_key"));
        expect(eq(names.foreign_key, two(18) + "_" + repeated("c", 19) + "y_fkey"));

        names = names_for(two(31), two(30) + "z", two(30) + "y");
        expect(eq(names.unique, two(14) + "_" + two(14) + "_key"));
        expect(eq(names.foreign_key, two(14) + "_" + two(14) + "_fkey"));

        names = names_for(repeated("t", 20), three(20) + "z", three(20) + "y");
        expect(eq(names.unique, repeated("t", 20) + "_" + three(12) + "_key"));

        names = names_for(four(15), "x" + two(29) + "z", "x" + two(29) + "y");
        expect(eq(names.primary_key, four(14) + "_pkey"));
        expect(eq(names.unique, four(7) + "_x" + two(14) + "_key"));
        expect(eq(names.foreign_key, four(7) + "_x" + two(13) + "_fkey"));
    };

    "a constraint on several columns joins their names"_test = [] {
        auto votes = table_with("votes", {"user_id", "post_id"});
        votes.primary_key = {{.columns = {"user_id", "post_id"}}};
        votes.unique = {{.columns = {"post_id", "user_id"}}};
        const auto result = migrated({}, {.tables = {votes}}).at(0);
        expect(eq(result.primary_key->name, std::string{"votes_pkey"}));
        expect(eq(result.unique.at(0).name, std::string{"votes_post_id_user_id_key"}));
    };

    "a taken name gets the first free number, in the order of the snapshot"_test = [] {
        // Three pairs of table and column that give the same name.
        auto first = table_with("a", {"b_c"});
        first.unique = {{.columns = {"b_c"}}};
        auto second = table_with("a_b", {"c"});
        second.unique = {{.columns = {"c"}}};
        // A table can take the name of a constraint too.
        const auto third = table_with("a_b_c_key1", {"d"});

        const auto result = migrated({}, {.tables = {third, second, first}});
        expect(eq(result.at(0).unique.at(0).name, std::string{"a_b_c_key"}));
        expect(eq(result.at(1).unique.at(0).name, std::string{"a_b_c_key2"}));
    };

    "a number makes a long name shorter"_test = [] {
        auto source = table_with(repeated("t", 63), {"cx", "cy"});
        const auto prefix = repeated("t", 56);
        source.unique = {{.columns = {"cx"}}, {.columns = {"cy"}}};
        auto other = table_with(prefix + "_cx_key", {"id"});
        const auto result = migrated({}, {.tables = {other, source}});
        expect(eq(result.at(1).unique.at(0).name, repeated("t", 55) + "_cx_key1"));
        expect(eq(result.at(1).unique.at(1).name, prefix + "_cy_key"));
    };

    "names in another schema are free"_test = [] {
        auto in_app = table_with("users", {"id"});
        in_app.primary_key = {{.columns = {"id"}}};
        auto elsewhere = in_app;
        elsewhere.name.schema = "other";
        auto without_schema = in_app;
        without_schema.name.schema.reset();
        for (const auto &table : migrated({}, {.tables = {in_app, elsewhere, without_schema}})) {
            expect(eq(table.primary_key->name, std::string{"users_pkey"}));
        }
    };

    "a table does not take the name of a foreign key"_test = [] {
        auto posts = table_with("posts", {"id", "user_id"});
        posts.primary_key = {{.columns = {"id"}}};
        posts.foreign_keys = {reference("user_id", posts.name, "id")};
        const auto result = migrated({}, {.tables = {posts, table_with("posts_user_id_fkey", {"id"})}});
        expect(eq(result.at(0).foreign_keys.at(0).name, std::string{"posts_user_id_fkey"}));
    };

    "two equal foreign keys get two names"_test = [] {
        auto posts = table_with("posts", {"id", "user_id"});
        posts.primary_key = {{.columns = {"id"}}};
        posts.foreign_keys = {reference("user_id", posts.name, "id"), reference("user_id", posts.name, "id")};
        const auto result = migrated({}, {.tables = {posts}});
        expect(eq(result.at(0).foreign_keys.at(0).name, std::string{"posts_user_id_fkey"}));
        expect(eq(result.at(0).foreign_keys.at(1).name, std::string{"posts_user_id_fkey1"}));
        const bool is_unchanged = migrated({.tables = result}, {.tables = {posts}}) == result;
        expect(is_unchanged);
    };

    "a constraint keeps the name in the snapshot"_test = [] {
        auto users = table_with("users", {"id", "email", "parent_id"});
        users.primary_key = {{.columns = {"id"}}};
        users.unique = {{.columns = {"email"}}};
        users.foreign_keys = {reference("parent_id", users.name, "id")};
        auto old = users;
        old.primary_key->name = "one";
        old.unique.at(0).name = "two";
        old.foreign_keys.at(0).name = "three";
        const bool is_unchanged = migrated({.tables = {old}}, {.tables = {users}}) == std::vector{old};
        expect(is_unchanged);
    };

    "a primary key keeps its name when it moves to other columns"_test = [] {
        auto users = table_with("users", {"id", "code"});
        users.primary_key = {{.columns = {"id"}}};
        const auto old = migrated({}, {.tables = {users}});
        users.primary_key = {{.columns = {"code"}}};
        users.unique = {{.columns = {"id"}}};
        auto result = migrated({.tables = old}, {.tables = {users}});
        expect(eq(result.at(0).primary_key->name, std::string{"users_pkey"}));

        // Also when its table is renamed in the same migration.
        const auto old_name = users.name;
        users.name.name = "people";
        result = migrated({.tables = old}, {.tables = {users}}, {.tables = {{.from = old_name, .to = users.name}}});
        expect(eq(result.at(0).primary_key->name, std::string{"users_pkey"}));
    };

    "a constraint keeps its name after its table and column are renamed"_test = [] {
        auto users = table_with("users", {"id", "email", "parent_id"});
        users.primary_key = {{.columns = {"id"}}};
        users.unique = {{.columns = {"email"}}};
        users.foreign_keys = {reference("parent_id", users.name, "id")};

        auto people = table_with("people", {"key", "mail", "parent_key"});
        people.primary_key = {{.columns = {"key"}}};
        people.unique = {{.columns = {"mail"}}};
        people.foreign_keys = {reference("parent_key", people.name, "key")};

        const auto result = migrated({.tables = migrated({}, {.tables = {users}})}, {.tables = {people}},
                                     {.tables = {{.from = users.name, .to = people.name}},
                                      .columns = {{.table = people.name, .from = "id", .to = "key"},
                                                  {.table = people.name, .from = "email", .to = "mail"},
                                                  {.table = people.name, .from = "parent_id", .to = "parent_key"}}});
        expect(eq(result.at(0).primary_key->name, std::string{"users_pkey"}));
        expect(eq(result.at(0).unique.at(0).name, std::string{"users_email_key"}));
        expect(eq(result.at(0).foreign_keys.at(0).name, std::string{"users_parent_id_fkey"}));
    };

    "a name in the old schema is taken, even when its table is dropped or renamed"_test = [] {
        // A unique column is renamed, and the next migration adds one with its old name.
        auto users = table_with("users", {"email"});
        users.unique = {{.columns = {"email"}}};
        auto renamed_users = table_with("users", {"old_email"});
        renamed_users.unique = {{.columns = {"old_email"}}};
        auto result = migrated({.tables = migrated({}, {.tables = {users}})}, {.tables = {renamed_users}},
                               {.columns = {{.table = users.name, .from = "email", .to = "old_email"}}});
        auto both = table_with("users", {"old_email", "email"});
        both.unique = {{.columns = {"old_email"}}, {.columns = {"email"}}};
        result = migrated({.tables = result}, {.tables = {both}});
        expect(eq(result.at(0).unique.at(0).name, std::string{"users_email_key"}));
        expect(eq(result.at(0).unique.at(1).name, std::string{"users_email_key1"}));

        // The dropped table is called like the first choice for the new constraint, and
        // so is the old name of the renamed one.
        auto a = table_with("a", {"b"});
        const auto dropped = table_with("a_b_key", {"id"});
        const auto renamed = table_with("a_b_key1", {"id"});
        const schema from{.tables = {a, dropped, renamed}};
        a.unique = {{.columns = {"b"}}};
        result = migrated(from, {.tables = {a, table_with("c", {"id"})}},
                          {.tables = {{.from = renamed.name, .to = {.schema = "app", .name = "c"}}}});
        expect(eq(result.at(0).unique.at(0).name, std::string{"a_b_key2"}));
    };

    "the name of a removed constraint is taken"_test = [] {
        auto users = table_with("users", {"id"});
        users.primary_key = {{.columns = {"id"}}};
        auto teams = users;
        teams.name.name = "teams";
        auto posts = table_with("posts", {"owner_id"});
        posts.foreign_keys = {reference("owner_id", users.name, "id")};
        const schema from{.tables = migrated({}, {.tables = {users, teams, posts}})};
        posts.foreign_keys = {reference("owner_id", teams.name, "id")};
        const auto result = migrated(from, {.tables = {users, teams, posts}});
        expect(eq(result.at(0).foreign_keys.at(0).name, std::string{"posts_owner_id_fkey1"}));
    };
};
