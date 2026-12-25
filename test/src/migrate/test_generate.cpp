// The text of up.sql and what generate_migration() says about it (SPEC-0010, rules 24
// to 29). test/src/runtime/test_generate.cpp runs the same kinds of change on a server.
#include <boost/ut.hpp>

#include "atlas/migrate/generate.hpp"

#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ut = boost::ut;

namespace generate_fixture {

using atlas::migrate::column;
using atlas::migrate::dropped_object;
using atlas::migrate::foreign_key_constraint;
using atlas::migrate::migration;
using atlas::migrate::renames;
using atlas::migrate::schema;
using atlas::migrate::table;
using atlas::migrate::table_name;

using lines = std::vector<std::string>;

constexpr std::string_view unwritten = "SELECT 'this step is not written yet'::integer;";

[[nodiscard]] auto in_app(std::string name) -> table_name {
    return {.schema = "app", .name = std::move(name)};
}

// app.users (id, email), with a primary key on id.
[[nodiscard]] auto users() -> table {
    return {.name = in_app("users"),
            .columns = {{.name = "id", .type = "bigint", .not_null = true}, {.name = "email", .type = "text"}},
            .primary_key = {{.columns = {"id"}}}};
}

// app.users with one column more.
[[nodiscard]] auto users_with(column extra) -> table {
    auto result = users();
    result.columns.push_back(std::move(extra));
    return result;
}

[[nodiscard]] auto reference(std::string column, table_name table, std::string referenced) -> foreign_key_constraint {
    return {.columns = {std::move(column)},
            .referenced_table = std::move(table),
            .referenced_columns = {std::move(referenced)}};
}

// app.posts (id, user_id), where user_id references app.users (id).
[[nodiscard]] auto posts() -> table {
    return {.name = in_app("posts"),
            .columns = {{.name = "id", .type = "bigint", .not_null = true}, {.name = "user_id", .type = "bigint"}},
            .primary_key = {{.columns = {"id"}}},
            .foreign_keys = {reference("user_id", in_app("users"), "id")}};
}

[[nodiscard]] auto generated(const schema &from, const schema &to, const renames &declared = {}) -> migration {
    using namespace ut;
    auto result = atlas::migrate::generate_migration(from, to, declared);
    expect(eq(result ? std::string{} : result.error().message, std::string{}));
    expect(result.has_value() >> fatal);
    return *std::move(result);
}

// The schema as the snapshot of a first migration holds it.
[[nodiscard]] auto snapshot_of(std::vector<table> tables) -> schema {
    return generated({}, {.tables = std::move(tables)}).contents;
}

[[nodiscard]] auto migrated(std::vector<table> from, std::vector<table> to, const renames &declared = {}) -> migration {
    return generated(snapshot_of(std::move(from)), {.tables = std::move(to)}, declared);
}

[[nodiscard]] auto error_of(const schema &from, const schema &to, const renames &declared = {}) -> std::string {
    const auto result = atlas::migrate::generate_migration(from, to, declared);
    return result ? "no error" : result.error().message;
}

// The sections joined as a file joins them.
[[nodiscard]] auto file_of(const lines &sections) -> std::string {
    std::string text;
    for (const auto &section : sections) {
        text += (text.empty() ? "" : "-- atlas: next\n") + section + "\n";
    }
    return text;
}

void expect_lines(const lines &actual, const lines &expected) {
    using namespace ut;
    expect((actual.size() == expected.size()) >> fatal) << actual.size() << "lines, not" << expected.size();
    for (std::size_t index = 0; index < actual.size(); ++index) {
        expect(eq(actual[index], expected[index]));
    }
}

void expect_file(const migration &result, const lines &sections) {
    ut::expect(ut::eq(result.up_sql, file_of(sections)));
}

} // namespace generate_fixture

ut::suite<"migrate/generate: statements"> migrate_generate_statements_suite = [] {
    using namespace ut;
    using namespace generate_fixture;

    "the same schema needs no migration"_test = [] {
        const auto result = migrated({users(), posts()}, {users(), posts()});
        expect(eq(result.up_sql, std::string{}));
        expect(result.changes.empty() && result.drops.empty() && result.warnings.empty());
        expect(eq(result.steps_by_hand, 0_ul));
        expect(generated({}, {}).changes.empty());
    };

    "the order of tables, columns and constraints is not a change"_test = [] {
        auto first = users_with({.name = "phone", .type = "text"});
        first.unique = {{.columns = {"email"}}, {.columns = {"phone"}}};
        first.foreign_keys = {reference("id", in_app("posts"), "id"), reference("id", in_app("users"), "id")};
        auto second = first;
        std::swap(second.columns.front(), second.columns.back());
        std::swap(second.unique.front(), second.unique.back());
        std::swap(second.foreign_keys.front(), second.foreign_keys.back());

        const auto result = migrated({first, posts()}, {posts(), second});
        expect(result.changes.empty());
        expect(eq(result.up_sql, std::string{}));
        // The snapshot follows the mapping all the same.
        const bool has_new_order = result.contents.tables.at(1).columns == second.columns;
        expect(has_new_order);
    };

    "new tables are created without foreign keys, which come last"_test = [] {
        auto new_users = users();
        new_users.columns.front().identity = true;
        new_users.columns.back() = {.name = "email", .type = "text", .not_null = true, .default_value = "'none'"};
        new_users.unique = {{.columns = {"email"}}};
        const auto result = migrated({}, {new_users, posts()});
        expect_file(result, {R"(CREATE TABLE "app"."posts" (
  "id" bigint NOT NULL,
  "user_id" bigint,
  CONSTRAINT "posts_pkey" PRIMARY KEY ("id")
);)",
                             R"(CREATE TABLE "app"."users" (
  "id" bigint GENERATED BY DEFAULT AS IDENTITY NOT NULL,
  "email" text NOT NULL DEFAULT 'none',
  CONSTRAINT "users_pkey" PRIMARY KEY ("id"),
  CONSTRAINT "users_email_key" UNIQUE ("email")
);)",
                             R"(ALTER TABLE "app"."posts" ADD CONSTRAINT "posts_user_id_fkey" )"
                             R"(FOREIGN KEY ("user_id") REFERENCES "app"."users" ("id");)"});
        expect_lines(result.changes, {"create table app.posts", "create table app.users"});
        expect(result.warnings.empty());
        expect(result.drops.empty());
    };

    "names are quoted and a table can have no schema"_test = [] {
        const auto result = migrated({}, {{.name = {.name = "a\"b"}, .columns = {{.name = "C", .type = "text"}}}});
        expect_file(result, {"CREATE TABLE \"a\"\"b\" (\n  \"C\" text\n);"});
    };

    "a new column that needs no value is added in one statement"_test = [] {
        const auto add = [](column extra) { return migrated({users()}, {users_with(std::move(extra))}); };

        auto result = add({.name = "phone", .type = "text"});
        expect_file(result, {R"(ALTER TABLE "app"."users" ADD COLUMN "phone" text;)"});
        expect_lines(result.changes, {"add column app.users.phone"});
        expect(result.warnings.empty());

        result = add({.name = "score", .type = "integer", .not_null = true, .default_value = "0"});
        expect_file(result, {R"(ALTER TABLE "app"."users" ADD COLUMN "score" integer NOT NULL DEFAULT 0;)"});
        expect(result.warnings.empty());

        result = add({.name = "number", .type = "bigint", .not_null = true, .identity = true});
        expect_file(result, {"-- warning: rewrites the table app.users, which nothing else can use meanwhile\n"
                             "ALTER TABLE \"app\".\"users\" ADD COLUMN \"number\" bigint "
                             "GENERATED BY DEFAULT AS IDENTITY NOT NULL;"});
        expect_lines(result.warnings, {"rewrites the table app.users, which nothing else can use meanwhile"});
        expect(eq(result.steps_by_hand, 0_ul));
    };

    "a new column that needs a value has a step by hand to fill it"_test = [] {
        const lines sections{R"(ALTER TABLE "app"."users" ADD COLUMN "phone" text;)",
                             "-- atlas: todo\n"
                             "-- Give app.users.phone a value in every row. The next section makes it NOT NULL.\n" +
                                 std::string{unwritten},
                             "-- warning: fails if app.users.phone is NULL in any row\n"
                             "ALTER TABLE \"app\".\"users\" ALTER COLUMN \"phone\" SET NOT NULL;"};
        auto result = migrated({users()}, {users_with({.name = "phone", .type = "text", .not_null = true})});
        expect_file(result, sections);
        expect_lines(result.changes, {"add column app.users.phone"});
        expect_lines(result.warnings, {"fails if app.users.phone is NULL in any row"});
        expect(eq(result.steps_by_hand, 1_ul));

        // A default of NULL gives no value either.
        result = migrated({users()},
                          {users_with({.name = "phone", .type = "text", .not_null = true, .default_value = "NULL"})});
        expect(eq(result.steps_by_hand, 1_ul));
    };

    "a type is widened in one statement, with a warning"_test = [] {
        const std::vector<std::pair<std::string, std::string>> widenings{
            {"smallint", "integer"}, {"smallint", "bigint"}, {"integer", "bigint"}, {"real", "double precision"}};
        for (const auto &[narrow, wide] : widenings) {
            const auto result = migrated({users_with({.name = "score", .type = narrow, .default_value = "1"})},
                                         {users_with({.name = "score", .type = wide, .default_value = "1"})});
            expect_file(result, {"-- warning: rewrites the table app.users, which nothing else can use meanwhile\n"
                                 "ALTER TABLE \"app\".\"users\" ALTER COLUMN \"score\" TYPE " +
                                 wide + ";"});
            expect_lines(result.changes, {"change the type of app.users.score from " + narrow + " to " + wide});
            expect(eq(result.warnings.size(), 1_ul));
        }
    };

    "a quoted default is set again when its type is widened"_test = [] {
        // PostgreSQL read '0.1' as a real, and would keep that value: 0.10000000149011612.
        const auto result =
            migrated({users_with({.name = "score", .type = "real", .default_value = "'0.1'"})},
                     {users_with({.name = "score", .type = "double precision", .default_value = "'0.1'"})});
        const std::string alter = R"(ALTER TABLE "app"."users" ALTER COLUMN "score" )";
        expect_file(result, {"-- warning: rewrites the table app.users, which nothing else can use meanwhile\n" +
                                 alter + "TYPE double precision;",
                             alter + "SET DEFAULT '0.1';"});
        expect_lines(result.changes, {"change the type of app.users.score from real to double precision"});
    };

    "nullability and defaults change in place"_test = [] {
        const auto change = [](column from, column to) {
            from.name = to.name = "phone";
            from.type = to.type = "text";
            return migrated({users_with(std::move(from))}, {users_with(std::move(to))});
        };
        const std::string alter = R"(ALTER TABLE "app"."users" ALTER COLUMN "phone" )";

        auto result = change({.not_null = true}, {});
        expect_file(result, {alter + "DROP NOT NULL;"});
        expect_lines(result.changes, {"allow NULL in app.users.phone"});
        expect(result.warnings.empty());

        result = change({}, {.not_null = true});
        expect_file(result, {"-- warning: fails if app.users.phone is NULL in any row\n" + alter + "SET NOT NULL;"});
        expect_lines(result.changes, {"forbid NULL in app.users.phone"});

        result = change({}, {.default_value = "'x'"});
        expect_file(result, {alter + "SET DEFAULT 'x';"});
        expect_lines(result.changes, {"set the default of app.users.phone to 'x'"});

        result = change({.default_value = "'x'"}, {.default_value = "'y'"});
        expect_file(result, {alter + "SET DEFAULT 'y';"});
        expect_lines(result.changes, {"change the default of app.users.phone from 'x' to 'y'"});

        result = change({.default_value = "'x'"}, {});
        expect_file(result, {alter + "DROP DEFAULT;"});
        expect_lines(result.changes, {"remove the default of app.users.phone"});
    };

    "a column changes in an order that PostgreSQL accepts"_test = [] {
        const std::string alter = R"(ALTER TABLE "app"."users" ALTER COLUMN "score" )";
        const std::string rewrites = "-- warning: rewrites the table app.users, which nothing else can use meanwhile\n";
        auto result = migrated({users_with({.name = "score", .type = "integer", .not_null = true, .identity = true})},
                               {users_with({.name = "score", .type = "bigint", .default_value = "5000000000"})});
        expect_file(result, {alter + "DROP IDENTITY;", rewrites + alter + "TYPE bigint;", alter + "DROP NOT NULL;",
                             alter + "SET DEFAULT 5000000000;"});

        result = migrated({users_with({.name = "score", .type = "integer", .default_value = "1"})},
                          {users_with({.name = "score", .type = "bigint", .default_value = "5000000000"})});
        expect_file(result,
                    {alter + "DROP DEFAULT;", rewrites + alter + "TYPE bigint;", alter + "SET DEFAULT 5000000000;"});
        expect_lines(result.changes, {"change the default of app.users.score from 1 to 5000000000",
                                      "change the type of app.users.score from integer to bigint"});
    };

    "constraints are added last and dropped first"_test = [] {
        auto unique_users = users();
        unique_users.unique = {{.columns = {"email"}}};
        auto free_posts = posts();
        free_posts.foreign_keys.clear();

        auto result = migrated({users(), free_posts}, {unique_users, posts()});
        expect_file(result, {"-- warning: fails if two rows of app.users have the same (email)\n"
                             R"(ALTER TABLE "app"."users" ADD CONSTRAINT "users_email_key" UNIQUE ("email");)",
                             "-- warning: fails if a row of app.posts has (user_id) without a match in app.users (id)\n"
                             R"(ALTER TABLE "app"."posts" ADD CONSTRAINT "posts_user_id_fkey" )"
                             R"(FOREIGN KEY ("user_id") REFERENCES "app"."users" ("id");)"});
        expect_lines(result.changes, {"add unique constraint users_email_key on app.users (email)",
                                      "add foreign key posts_user_id_fkey on app.posts (user_id) to app.users (id)"});
        expect(eq(result.warnings.size(), 2_ul));

        result = migrated({unique_users, posts()}, {users(), free_posts});
        expect_file(result, {R"(ALTER TABLE "app"."posts" DROP CONSTRAINT "posts_user_id_fkey";)",
                             R"(ALTER TABLE "app"."users" DROP CONSTRAINT "users_email_key";)"});
        expect_lines(result.changes, {"drop foreign key posts_user_id_fkey on app.posts (user_id) to app.users (id)",
                                      "drop unique constraint users_email_key on app.users (email)"});
        expect(result.warnings.empty());
        expect(result.drops.empty());
    };

    "a declared rename comes first, and nothing else changes with it"_test = [] {
        auto people = users();
        people.name = in_app("people");
        people.columns.front().name = "key";
        people.primary_key->columns = {"key"};
        auto new_posts = posts();
        new_posts.foreign_keys = {reference("user_id", people.name, "key")};
        const auto result = migrated({users(), posts()}, {people, new_posts},
                                     {.tables = {{.from = users().name, .to = people.name}},
                                      .columns = {{.table = people.name, .from = "id", .to = "key"}}});
        expect_file(result, {R"(ALTER TABLE "app"."users" RENAME TO "people";)",
                             R"(ALTER TABLE "app"."people" RENAME COLUMN "id" TO "key";)"});
        expect_lines(result.changes, {"rename table app.users to app.people", "rename column app.people.id to key"});
    };

    "a drop marks the file as destructive"_test = [] {
        auto result = migrated(
            {users()},
            {{.name = users().name, .columns = {users().columns.front()}, .primary_key = users().primary_key}});
        expect(eq(result.up_sql,
                  std::string{"-- atlas: destructive\nALTER TABLE \"app\".\"users\" DROP COLUMN \"email\";\n"}));
        expect_lines(result.changes, {"drop column app.users.email"});
        const bool drops_column =
            result.drops == std::vector<dropped_object>{{.table = users().name, .column = "email"}};
        expect(drops_column);

        // Two tables that reference each other.
        auto old_users = users();
        old_users.foreign_keys = {reference("id", posts().name, "id")};
        result = migrated({old_users, posts()}, {});
        expect(eq(result.up_sql, "-- atlas: destructive\n" +
                                     file_of({R"(ALTER TABLE "app"."posts" DROP CONSTRAINT "posts_user_id_fkey";)",
                                              R"(ALTER TABLE "app"."users" DROP CONSTRAINT "users_id_fkey";)",
                                              R"(DROP TABLE "app"."posts";)", R"(DROP TABLE "app"."users";)"})));
        expect_lines(result.changes, {"drop table app.posts", "drop table app.users"});
        const bool drops_tables =
            result.drops == std::vector<dropped_object>{{.table = posts().name}, {.table = users().name}};
        expect(drops_tables);
        expect(result.contents.tables.empty());
    };

    "a dropped column loses its constraints first"_test = [] {
        auto old_posts = posts();
        old_posts.unique = {{.columns = {"user_id"}}};
        auto new_posts = posts();
        new_posts.columns.pop_back();
        new_posts.foreign_keys.clear();
        const auto result = migrated({users(), old_posts}, {users(), new_posts});
        expect(eq(result.up_sql, "-- atlas: destructive\n" +
                                     file_of({R"(ALTER TABLE "app"."posts" DROP CONSTRAINT "posts_user_id_fkey";)",
                                              R"(ALTER TABLE "app"."posts" DROP CONSTRAINT "posts_user_id_key";)",
                                              R"(ALTER TABLE "app"."posts" DROP COLUMN "user_id";)"})));
    };

    "every kind of statement has its place"_test = [] {
        // The order of rule 29, in one migration.
        auto old_users = users_with({.name = "age", .type = "text"});
        old_users.columns.push_back({.name = "score", .type = "integer"});
        old_users.unique = {{.columns = {"score"}}};
        auto new_users = users_with({.name = "age", .type = "integer"});
        new_users.columns.at(1).name = "mail";
        new_users.columns.push_back({.name = "phone", .type = "text", .not_null = true});
        new_users.columns.push_back({.name = "score", .type = "bigint"});
        new_users.unique = {{.columns = {"phone"}}};
        auto teams = users();
        teams.name = in_app("teams");
        auto new_posts = posts();
        new_posts.name = in_app("articles");
        new_posts.columns.back().name = "team_id";
        new_posts.foreign_keys = {reference("team_id", teams.name, "id")};
        const table old_logs{.name = in_app("logs"), .columns = {{.name = "id", .type = "bigint"}}};

        const auto result = migrated({old_users, posts(), old_logs}, {teams, new_users, new_posts},
                                     {.tables = {{.from = posts().name, .to = new_posts.name}},
                                      .columns = {{.table = users().name, .from = "email", .to = "mail"}}});
        lines starts;
        std::string_view rest = result.up_sql;
        while (!rest.empty()) {
            const auto line = rest.substr(0, rest.find('\n'));
            rest.remove_prefix(line.size() + 1);
            if (!line.starts_with("--") && !line.starts_with("  ") && line != ");") {
                starts.emplace_back(line);
            }
        }
        expect_lines(starts,
                     {R"(ALTER TABLE "app"."posts" RENAME TO "articles";)",
                      R"(ALTER TABLE "app"."users" RENAME COLUMN "email" TO "mail";)",
                      R"(ALTER TABLE "app"."articles" DROP CONSTRAINT "posts_user_id_fkey";)",
                      R"(ALTER TABLE "app"."users" DROP CONSTRAINT "users_score_key";)",
                      R"(CREATE TABLE "app"."teams" ()", R"(ALTER TABLE "app"."articles" ADD COLUMN "team_id" bigint;)",
                      R"(ALTER TABLE "app"."users" ADD COLUMN "phone" text;)", std::string{unwritten},
                      R"(ALTER TABLE "app"."users" ALTER COLUMN "phone" SET NOT NULL;)",
                      R"(ALTER TABLE "app"."users" ALTER COLUMN "score" TYPE bigint;)", std::string{unwritten},
                      R"(ALTER TABLE "app"."users" ADD CONSTRAINT "users_phone_key" UNIQUE ("phone");)",
                      R"(ALTER TABLE "app"."articles" ADD CONSTRAINT "articles_team_id_fkey" )"
                      R"(FOREIGN KEY ("team_id") REFERENCES "app"."teams" ("id");)",
                      R"(ALTER TABLE "app"."articles" DROP COLUMN "user_id";)", R"(DROP TABLE "app"."logs";)"});
        expect(eq(result.steps_by_hand, 2_ul));
    };
};

ut::suite<"migrate/generate: step by hand"> migrate_generate_step_by_hand_suite = [] {
    using namespace ut;
    using namespace generate_fixture;

    const auto step = [](const std::string &comment) {
        return "-- atlas: todo\n-- Make these changes:\n" + comment + std::string{unwritten};
    };
    const std::string unchanged = "-- These do not change, but PostgreSQL can refuse the step until they are dropped. "
                                  "Create them again after it:\n";

    "a type change that is not a widening"_test = [&] {
        const std::vector<std::pair<std::string, std::string>> changes{
            {"text", "integer"},          {"bigint", "integer"},
            {"double precision", "real"}, {"integer", "double precision"},
            {"smallint[]", "integer[]"},  {"character varying(80)", "text"}};
        for (const auto &[from, to] : changes) {
            const auto result =
                migrated({users_with({.name = "age", .type = from})}, {users_with({.name = "age", .type = to})});
            const auto change = "change the type of app.users.age from " + from + " to " + to;
            expect_file(result, {step("--   " + change + "\n")});
            expect_lines(result.changes, {change});
            expect(eq(result.steps_by_hand, 1_ul));
            expect(result.warnings.empty());
        }
    };

    "an identity on an existing column"_test = [&] {
        const auto result =
            migrated({users_with({.name = "number", .type = "bigint", .default_value = "1"})},
                     {users_with({.name = "number", .type = "bigint", .not_null = true, .identity = true})});
        expect_file(result, {step("--   remove the default of app.users.number\n"
                                  "--   forbid NULL in app.users.number\n"
                                  "--   add an identity to app.users.number\n")});
    };

    "a primary key that is added or removed"_test = [&] {
        auto without_key = users();
        without_key.primary_key.reset();
        expect_file(migrated({without_key}, {users()}), {step("--   add primary key users_pkey on app.users (id)\n")});
        expect_file(migrated({users()}, {without_key}), {step("--   drop primary key users_pkey on app.users (id)\n")});
    };

    "a primary key that moves to another column"_test = [&] {
        const auto code = column{.name = "code", .type = "text", .not_null = true};
        auto old_users = users_with(code);
        old_users.unique = {{.columns = {"code"}}};
        auto new_users = users_with(code);
        new_users.primary_key->columns = {"code"};
        new_users.columns.erase(new_users.columns.begin());
        const auto result = migrated({old_users}, {new_users});
        expect(eq(result.up_sql, "-- atlas: destructive\n" +
                                     file_of({step("--   drop primary key users_pkey on app.users (id)\n"
                                                   "--   drop unique constraint users_code_key on app.users (code)\n"
                                                   "--   drop column app.users.id\n"
                                                   "--   add primary key users_pkey on app.users (code)\n")})));
        const bool drops_column = result.drops == std::vector<dropped_object>{{.table = users().name, .column = "id"}};
        expect(drops_column);
    };

    "the step has every change to its columns, and lists what depends on them"_test = [&] {
        auto old_users = users_with({.name = "code", .type = "text", .not_null = true, .default_value = "'a\r\nb\nc'"});
        old_users.columns.push_back({.name = "old_code", .type = "text"});
        old_users.unique = {{.columns = {"code"}}, {.columns = {"email", "code"}}};
        auto new_users = users_with({.name = "code", .type = "uuid", .default_value = "'a\r\nb\nc'"});
        new_users.columns.push_back({.name = "old_code", .type = "text", .default_value = "'x'"});
        new_users.unique = {{.columns = {"code"}}, {.columns = {"code", "old_code"}}};
        auto old_posts = posts();
        old_posts.columns.push_back({.name = "user_code", .type = "text"});
        old_posts.foreign_keys.push_back(reference("user_code", users().name, "code"));
        auto new_posts = old_posts;
        new_posts.columns.back().type = "uuid";

        const auto result = migrated({old_users, old_posts}, {new_users, new_posts});
        expect_file(
            result,
            {R"(ALTER TABLE "app"."users" ALTER COLUMN "old_code" SET DEFAULT 'x';)",
             step("--   change the type of app.posts.user_code from text to uuid\n"
                  "--   drop unique constraint users_email_code_key on app.users (email, code)\n"
                  "--   change the type of app.users.code from text to uuid\n"
                  "--   allow NULL in app.users.code\n" +
                  unchanged +
                  "--   foreign key posts_user_code_fkey on app.posts (user_code) to app.users (code)\n"
                  "--   the default of app.users.code: 'a b c'\n"
                  "--   unique constraint users_code_key on app.users (code)\n"),
             "-- warning: fails if two rows of app.users have the same (code, old_code)\n"
             R"(ALTER TABLE "app"."users" ADD CONSTRAINT "users_code_old_code_key" UNIQUE ("code", "old_code");)"});
    };

    "a foreign key that changes is not part of the step"_test = [&] {
        auto old_users = users_with({.name = "code", .type = "text"});
        old_users.unique = {{.columns = {"code"}}};
        auto old_posts = posts();
        old_posts.columns.push_back({.name = "code", .type = "text"});
        old_posts.foreign_keys = {reference("code", users().name, "code")};
        auto new_posts = old_posts;
        new_posts.columns.back().type = "bigint";
        new_posts.foreign_keys = {reference("code", users().name, "id")};
        const auto result = migrated({old_users, old_posts}, {old_users, new_posts});
        expect_file(result, {R"(ALTER TABLE "app"."posts" DROP CONSTRAINT "posts_code_fkey";)",
                             step("--   change the type of app.posts.code from text to bigint\n"),
                             "-- warning: fails if a row of app.posts has (code) without a match in app.users (id)\n"
                             R"(ALTER TABLE "app"."posts" ADD CONSTRAINT "posts_code_fkey1" )"
                             R"(FOREIGN KEY ("code") REFERENCES "app"."users" ("id");)"});
    };
};

ut::suite<"migrate/generate: errors"> migrate_generate_errors_suite = [] {
    using namespace ut;
    using namespace generate_fixture;

    "a rename must match the two schemas"_test = [] {
        const auto from = snapshot_of({users(), posts()});
        auto people = users();
        people.name = in_app("people");
        auto new_posts = posts();
        new_posts.foreign_keys = {reference("user_id", people.name, "id")};
        const schema to{.tables = {people, new_posts}};

        const auto table_error = [&](std::string old_name, table_name new_name) {
            return error_of(from, to, {.tables = {{.from = in_app(std::move(old_name)), .to = std::move(new_name)}}});
        };
        expect(
            eq(table_error("teams", people.name),
               std::string{R"(cannot rename table "app.teams" to "app.people": the old name is not in the snapshot)"}));
        expect(eq(
            table_error("posts", people.name),
            std::string{R"(cannot rename table "app.posts" to "app.people": the old name is still in the mapping)"}));
        expect(
            eq(table_error("users", in_app("teams")),
               std::string{R"(cannot rename table "app.users" to "app.teams": the new name is not in the mapping)"}));
        expect(eq(
            table_error("users", posts().name),
            std::string{R"(cannot rename table "app.users" to "app.posts": the new name is already in the snapshot)"}));
        expect(eq(table_error("users", {.schema = "other", .name = "people"}),
                  std::string{R"(cannot rename table "app.users" to "other.people": )"
                              "a rename cannot move a table to another schema"}));

        const auto column_error = [](table_name table, std::string old_name, std::string new_name) {
            auto renamed = users();
            renamed.columns.back().name = "mail";
            return error_of(
                snapshot_of({users()}), {.tables = {renamed, posts()}},
                {.columns = {{.table = std::move(table), .from = std::move(old_name), .to = std::move(new_name)}}});
        };
        expect(eq(column_error(users().name, "phone", "mail"),
                  std::string{R"(cannot rename column "phone" of table "app.users" to "mail": )"
                              "the old name is not in the snapshot"}));
        expect(eq(column_error(users().name, "id", "mail"),
                  std::string{R"(cannot rename column "id" of table "app.users" to "mail": )"
                              "the old name is still in the mapping"}));
        expect(eq(column_error(users().name, "email", "phone"),
                  std::string{R"(cannot rename column "email" of table "app.users" to "phone": )"
                              "the new name is not in the mapping"}));
        expect(eq(column_error(users().name, "email", "id"),
                  std::string{R"(cannot rename column "email" of table "app.users" to "id": )"
                              "the new name is already in the snapshot"}));
        expect(eq(column_error(posts().name, "id", "key"),
                  std::string{R"(cannot rename column "id" of table "app.posts" to "key": )"
                              "the table is not in the snapshot"}));
        expect(eq(column_error(in_app("teams"), "id", "key"),
                  std::string{R"(cannot rename column "id" of table "app.teams" to "key": )"
                              "the table is not in the snapshot"}));
    };

    "a name takes part in one rename only"_test = [] {
        const auto from = snapshot_of({{.name = in_app("a")}, {.name = in_app("b")}});
        const schema to{.tables = {{.name = in_app("c")}, {.name = in_app("d")}}};
        const auto rename = [](std::string old_name, std::string new_name) {
            return atlas::migrate::table_rename{.from = in_app(std::move(old_name)), .to = in_app(std::move(new_name))};
        };
        expect(eq(error_of(from, to, {.tables = {rename("a", "c"), rename("b", "d")}}), std::string{"no error"}));
        expect(eq(error_of(from, to, {.tables = {rename("a", "c"), rename("b", "c")}}),
                  std::string{R"(cannot rename table "app.b" to "app.c": the new name is already in the snapshot)"}));
        expect(eq(error_of(from, to, {.tables = {rename("a", "c"), rename("a", "d")}}),
                  std::string{R"(cannot rename table "app.a" to "app.d": the old name is not in the snapshot)"}));
    };

    "a line that reads as an instruction stops generation"_test = [] {
        const auto with_note = [](std::string literal) {
            return users_with({.name = "note", .type = "text", .default_value = std::move(literal)});
        };
        const std::string problem =
            R"(column "note" of table "app.users": its definition has a line that starts with "-- atlas:")";
        for (const std::string line : {"-- atlas: next", "--atlas: next", "  -- ATLAS:todo", "\t- -atlas :"}) {
            const schema unsafe{.tables = {with_note("'a\n" + line + "\nb'")}};
            expect(eq(error_of({}, unsafe), problem)) << line;
            expect(eq(error_of(snapshot_of({users()}), unsafe), problem)) << line;
            expect(eq(error_of(snapshot_of({with_note("'a'")}), unsafe), problem)) << line;
            expect(eq(error_of({}, {.tables = {with_note("'a\r\n" + line + "'")}}), problem)) << line;
        }
        for (const std::string text :
             {"'-- atlas: next'", "'a -- atlas: next'", "'a\n-- atlasnext'", "'a\n-- warning: b'"}) {
            expect(eq(error_of({}, {.tables = {with_note(text)}}), std::string{"no error"})) << text;
        }

        // A default that is not written again does no harm.
        auto old = snapshot_of({with_note("'a'")});
        old.tables.at(0).columns.back().default_value = "'a\n-- atlas: next'";
        auto same = with_note("'a\n-- atlas: next'");
        same.columns.push_back({.name = "phone", .type = "text"});
        expect_file(generated(old, {.tables = {same}}), {R"(ALTER TABLE "app"."users" ADD COLUMN "phone" text;)"});
    };

    "a schema must be valid"_test = [] {
        const schema unnamed{.tables = {users()}};
        expect(eq(error_of(unnamed, unnamed),
                  std::string{R"(the old schema is not valid: table "app.users": the name of a constraint is empty)"}));

        const auto new_error = [](table source) { return error_of({}, {.tables = {std::move(source)}}); };
        const std::string start = R"(the new schema is not valid: table "app.users": )";
        expect(eq(error_of({}, {.tables = {users(), users()}}), start + "two entities map to it"));
        expect(eq(new_error(users_with({.name = "id", .type = "text"})), start + R"(it has two columns "id")"));

        auto wrong = users();
        wrong.primary_key->columns = {"key"};
        expect(eq(new_error(wrong), start + R"(a constraint is on column "key", which does not exist)"));
        wrong = users();
        wrong.unique = {{}};
        expect(eq(new_error(wrong), start + "a constraint has no columns"));
        wrong = users();
        wrong.foreign_keys = {reference("email", in_app("teams"), "id")};
        expect(eq(new_error(wrong), start + R"(a foreign key references table "app.teams", which does not exist)"));
        wrong.foreign_keys = {reference("email", users().name, "email")};
        expect(eq(new_error(wrong), start + R"(a foreign key references columns of table "app.users" that are )"
                                            "neither its primary key nor unique"));
    };
};
