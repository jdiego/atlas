// Runs generated migrations on a server, on tables with rows, and compares the result
// with the catalog of PostgreSQL (SPEC-0010, rules 24 to 30 and Acceptance).
#include <boost/ut.hpp>

#include "../../async/async_test_support.hpp"
#include "atlas/migrate/describe.hpp"
#include "atlas/migrate/generate.hpp"
#include "atlas/migrate/snapshot.hpp"
#include "atlas/pg/connection.hpp"
#include "atlas/schema/ddl.hpp"
#include "atlas/schema/mapping.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <sys/wait.h>
#include <unistd.h>

namespace ut = boost::ut;

namespace generate_server_fixture {

using atlas::migrate::column;
using atlas::migrate::foreign_key_constraint;
using atlas::migrate::migration;
using atlas::migrate::renames;
using atlas::migrate::schema;
using atlas::migrate::table;
using atlas::migrate::table_name;

using row = std::vector<std::string>;
using rows = std::vector<row>;

[[nodiscard]] auto named(std::string name) -> table_name {
    return {.schema = "atlas_generate", .name = std::move(name)};
}

[[nodiscard]] auto reference(std::string column, std::string table, std::string referenced) -> foreign_key_constraint {
    return {.columns = {std::move(column)},
            .referenced_table = named(std::move(table)),
            .referenced_columns = {std::move(referenced)}};
}

[[nodiscard]] auto generated(const schema &from, const schema &to, const renames &declared = {}) -> migration {
    using namespace ut;
    auto result = atlas::migrate::generate_migration(from, to, declared);
    expect(eq(result ? std::string{} : result.error().message, std::string{}));
    expect(result.has_value() >> fatal);
    return *std::move(result);
}

struct section {
    std::string text;
    bool is_by_hand;
};

// Splits up.sql as SPEC-0009, rules 9 and 10, says: by lines, without reading the SQL.
[[nodiscard]] auto sections_of(std::string_view sql) -> std::vector<section> {
    std::vector<section> sections(sql.empty() ? 0 : 1);
    while (!sql.empty()) {
        const auto line = sql.substr(0, sql.find('\n'));
        sql.remove_prefix(line.size() + 1);
        if (line == "-- atlas: next") {
            sections.emplace_back();
        } else {
            sections.back().text += std::string{line} + "\n";
            sections.back().is_by_hand |= line == "-- atlas: todo";
        }
    }
    return sections;
}

// The columns of the schema: table, name, type, NOT NULL, identity and default.
constexpr std::string_view columns_query = R"(
SELECT c.relname, a.attname, format_type(a.atttypid, a.atttypmod), a.attnotnull, a.attidentity,
       pg_get_expr(d.adbin, d.adrelid)
FROM pg_attribute a
JOIN pg_class c ON c.oid = a.attrelid
LEFT JOIN pg_attrdef d ON d.adrelid = a.attrelid AND d.adnum = a.attnum
WHERE c.relnamespace = 'atlas_generate'::regnamespace AND c.relkind = 'r' AND a.attnum > 0 AND NOT a.attisdropped
ORDER BY c.relname COLLATE "C", a.attname COLLATE "C")";

// The constraints: table, name, kind, columns, referenced table and referenced columns.
constexpr std::string_view constraints_query = R"(
SELECT c.relname, k.conname, k.contype,
       (SELECT string_agg(a.attname, ',' ORDER BY n) FROM unnest(k.conkey) WITH ORDINALITY u(num, n)
        JOIN pg_attribute a ON a.attrelid = k.conrelid AND a.attnum = u.num),
       coalesce(r.relname, ''),
       coalesce((SELECT string_agg(a.attname, ',' ORDER BY n) FROM unnest(k.confkey) WITH ORDINALITY u(num, n)
                 JOIN pg_attribute a ON a.attrelid = k.confrelid AND a.attnum = u.num), '')
FROM pg_constraint k
JOIN pg_class c ON c.oid = k.conrelid
LEFT JOIN pg_class r ON r.oid = k.confrelid
WHERE k.connamespace = 'atlas_generate'::regnamespace AND k.contype IN ('p', 'u', 'f')
ORDER BY c.relname COLLATE "C", k.conname COLLATE "C")";

[[nodiscard]] auto joined(const std::vector<std::string> &columns) -> std::string {
    std::string text;
    for (const auto &column : columns) {
        text += (text.empty() ? "" : ",") + column;
    }
    return text;
}

// What constraints_query must return for a schema.
[[nodiscard]] auto expected_constraints(const schema &source) -> rows {
    rows expected;
    for (const auto &table : source.tables) {
        if (table.primary_key) {
            expected.push_back(
                {table.name.name, table.primary_key->name, "p", joined(table.primary_key->columns), "", ""});
        }
        for (const auto &key : table.unique) {
            expected.push_back({table.name.name, key.name, "u", joined(key.columns), "", ""});
        }
        for (const auto &key : table.foreign_keys) {
            expected.push_back({table.name.name, key.name, "f", joined(key.columns), key.referenced_table.name,
                                joined(key.referenced_columns)});
        }
    }
    std::ranges::sort(expected);
    return expected;
}

[[nodiscard]] auto shown(const rows &source) -> std::string {
    std::string text;
    for (const auto &fields : source) {
        for (const auto &field : fields) {
            text += field + "|";
        }
        text += "\n";
    }
    return text;
}

// A connection with an empty schema called atlas_generate, which it drops at the end.
class database {
public:
    explicit database(std::string_view conninfo) : connection_(*atlas::pg::connection::connect(conninfo)) {
        run("SET client_min_messages = warning");
        empty();
    }
    ~database() {
        std::ignore = connection_.exec("ROLLBACK");
        std::ignore = connection_.exec("DROP SCHEMA IF EXISTS atlas_generate CASCADE");
    }
    database(const database &) = delete;
    database(database &&) = delete;
    auto operator=(const database &) -> database & = delete;
    auto operator=(database &&) -> database & = delete;

    // The error, or an empty text. The extended protocol refuses more than one
    // statement, as a section must have only one.
    [[nodiscard]] auto try_run(const std::string &sql) -> std::string {
        const auto result = connection_.exec_params(sql, {});
        return result ? std::string{} : result.error().message;
    }

    auto run(const std::string &sql) -> rows {
        using namespace ut;
        const auto result = connection_.exec_params(sql, {});
        expect(eq(result ? std::string{} : result.error().message, std::string{})) << sql;
        expect(result.has_value() >> fatal);
        rows found(result->rows());
        for (std::size_t index = 0; index < found.size(); ++index) {
            for (std::size_t field = 0; field < result->columns(); ++field) {
                const auto cell = result->get(index, field);
                found[index].emplace_back(cell && *cell ? **cell : "NULL");
            }
        }
        return found;
    }

    void empty() {
        run("DROP SCHEMA IF EXISTS atlas_generate CASCADE");
        run("CREATE SCHEMA atlas_generate");
        run("SET search_path = atlas_generate");
    }

    // Runs a migration in one transaction. Each step by hand is replaced by the next
    // list of statements, and `after` runs at the end.
    void apply(const migration &source, const std::vector<std::vector<std::string>> &steps = {},
               const std::vector<std::string> &after = {}) {
        using namespace ut;
        expect(eq(source.steps_by_hand, steps.size()));
        auto step = steps.begin();
        run("BEGIN");
        for (const auto &section : sections_of(source.up_sql)) {
            if (!section.is_by_hand) {
                run(section.text);
                continue;
            }
            // A tool that does not know Atlas stops here.
            run("SAVEPOINT step");
            expect(try_run(section.text).contains("invalid input syntax for type integer"));
            run("ROLLBACK TO step");
            expect((step != steps.end()) >> fatal);
            for (const auto &statement : *step++) {
                run(statement);
            }
        }
        for (const auto &statement : after) {
            run(statement);
        }
        run("COMMIT");
    }

private:
    atlas::pg::connection connection_;
};

struct change {
    std::vector<table> from;
    std::vector<std::string> inserts; // rows for the old tables
    std::vector<table> to;
    renames declared{};
    std::vector<std::vector<std::string>> steps{}; // what a person writes in each step by hand
    std::vector<std::string> after{};              // and in sections that they add at the end
    std::string query;                             // what to read after the migration
    rows found;                                    // and what it must return
};

// Creates the old tables with rows, migrates them, and checks the rows and the catalog.
auto migrate(database &server, const change &scenario) -> migration {
    using namespace ut;
    server.empty();
    const auto initial = generated({}, {.tables = scenario.from});
    server.apply(initial);
    for (const auto &insert : scenario.inserts) {
        server.run(insert);
    }
    auto result = generated(initial.contents, {.tables = scenario.to}, scenario.declared);
    server.apply(result, scenario.steps, scenario.after);

    expect(eq(shown(server.run(scenario.query)), shown(scenario.found)));
    expect(eq(shown(server.run(std::string{constraints_query})), shown(expected_constraints(result.contents))));
    const auto columns = server.run(std::string{columns_query});

    // A second migration has nothing to do, also from what the snapshot file holds.
    const auto file = atlas::migrate::write_snapshot({.contents = result.contents});
    expect(file.has_value() >> fatal);
    const auto read = atlas::migrate::read_snapshot(*file, "schema.json");
    expect(read.has_value() >> fatal);
    expect(eq(generated(read->contents, {.tables = scenario.to}).up_sql, std::string{}));

    // The same columns as when the new tables are created from nothing.
    server.empty();
    server.apply(generated({}, {.tables = scenario.to}));
    expect(eq(shown(columns), shown(server.run(std::string{columns_query}))));
    return result;
}

// users (id, name) with two rows, and posts (id, user_id) with one row of the first user.
[[nodiscard]] auto users() -> table {
    return {.name = named("users"),
            .columns = {{.name = "id", .type = "integer", .not_null = true}, {.name = "name", .type = "text"}},
            .primary_key = {{.columns = {"id"}}}};
}

[[nodiscard]] auto users_with(column extra) -> table {
    auto result = users();
    result.columns.push_back(std::move(extra));
    return result;
}

[[nodiscard]] auto posts() -> table {
    return {.name = named("posts"),
            .columns = {{.name = "id", .type = "integer", .not_null = true}, {.name = "user_id", .type = "integer"}},
            .primary_key = {{.columns = {"id"}}},
            .foreign_keys = {reference("user_id", "users", "id")}};
}

const std::vector<std::string> insert_users{"INSERT INTO users (id, name) VALUES (1, 'Ana'), (2, 'Bia')"};
const std::vector<std::string> insert_all{"INSERT INTO users (id, name) VALUES (1, 'Ana'), (2, 'Bia')",
                                          "INSERT INTO posts (id, user_id) VALUES (7, 1)"};

// For the test of names: a table, and its columns with a constraint.
struct declared_table {
    std::string name;
    std::string unique;
    std::string foreign_key;
};

} // namespace generate_server_fixture

namespace generate_mapping_fixture {

struct Book;

struct Author {
    std::int64_t id{};
    std::string email{};
    std::optional<std::int32_t> best_book_id{};
};

struct Book {
    std::int32_t id{};
    std::int64_t author_id{};
    double price{};
};

constexpr auto atlas_mapping(Author *) {
    using namespace atlas;
    return make_table<Author>("atlas_generate.authors", make_column("id", &Author::id, primary_key(), generated()),
                              make_column("email", &Author::email, unique()),
                              make_column("best_book_id", &Author::best_book_id, references<Book>(&Book::id)));
}

constexpr auto atlas_mapping(Book *) {
    using namespace atlas;
    return make_table<Book>("atlas_generate.books", make_column("id", &Book::id, primary_key()),
                            make_column("author_id", &Book::author_id, references<Author>(&Author::id)),
                            make_column("price", &Book::price, default_value(9.5)));
}

} // namespace generate_mapping_fixture

ut::suite<"runtime/generate/integration"> runtime_generate_integration_suite = [] {
    using namespace ut;
    using namespace generate_server_fixture;

    const auto connection = atlas_test::conninfo();
    if (!connection) {
        skip / "requires a live server via ATLAS_TEST_CONNINFO"_test = [] {};
        return;
    }
    // Boost.UT runs each test where it is declared, so they can share a connection.
    database server{*connection};

    "a new table, and a new foreign key to it"_test = [&] {
        auto new_users = users_with({.name = "team_id", .type = "integer"});
        new_users.foreign_keys = {reference("team_id", "teams", "id")};
        auto teams = users();
        teams.name = named("teams");
        teams.columns.front().identity = true;
        teams.unique = {{.columns = {"name"}}};
        teams.foreign_keys = {reference("id", "users", "id")};
        const auto result = migrate(server, {.from = {users()},
                                             .inserts = insert_users,
                                             .to = {new_users, teams},
                                             .query = "SELECT * FROM users ORDER BY id",
                                             .found = {{"1", "Ana", "NULL"}, {"2", "Bia", "NULL"}}});
        expect(eq(result.steps_by_hand, 0_ul));
    };

    "new columns that need no value"_test = [&] {
        auto wide = users_with({.name = "phone", .type = "text"});
        wide.columns.push_back({.name = "score", .type = "real", .not_null = true, .default_value = "-0.5"});
        wide.columns.push_back({.name = "note", .type = "character varying(9)", .default_value = R"(E'a\\b''c')"});
        wide.columns.push_back({.name = "number", .type = "bigint", .not_null = true, .identity = true});
        migrate(server, {.from = {users()},
                         .inserts = insert_users,
                         .to = {wide},
                         .query = "SELECT * FROM users ORDER BY id",
                         .found = {{"1", "Ana", "NULL", "-0.5", R"(a\b'c)", "1"},
                                   {"2", "Bia", "NULL", "-0.5", R"(a\b'c)", "2"}}});
    };

    "new columns that need a value are filled by hand"_test = [&] {
        auto wide = users_with({.name = "phone", .type = "text", .not_null = true});
        wide.columns.push_back({.name = "code", .type = "integer", .not_null = true, .default_value = "NULL"});
        wide.unique = {{.columns = {"code"}}};
        migrate(server, {.from = {users()},
                         .inserts = insert_users,
                         .to = {wide},
                         .steps = {{"UPDATE users SET phone = 'none'"}, {"UPDATE users SET code = id * 10"}},
                         .query = "SELECT * FROM users ORDER BY id",
                         .found = {{"1", "Ana", "none", "10"}, {"2", "Bia", "none", "20"}}});
    };

    "widened types keep every value"_test = [&] {
        auto narrow = users_with({.name = "a", .type = "smallint", .not_null = true, .default_value = "-3"});
        narrow.columns.push_back({.name = "b", .type = "smallint", .default_value = "12"});
        narrow.columns.push_back({.name = "c", .type = "integer"});
        narrow.columns.push_back({.name = "d", .type = "real", .default_value = "0.1"});
        narrow.unique = {{.columns = {"c"}}};
        auto wide = narrow;
        wide.columns.at(2).type = "integer";
        wide.columns.at(3).type = "bigint";
        wide.columns.at(4).type = "bigint";
        wide.columns.at(5).type = "double precision";
        migrate(server, {.from = {narrow},
                         .inserts = {"INSERT INTO users VALUES (1, 'Ana', -32768, 32767, 2147483647, 0.25)"},
                         .to = {wide},
                         .query = "SELECT * FROM users",
                         .found = {{"1", "Ana", "-32768", "32767", "2147483647", "0.25"}}});
    };

    "a default means the same after its type is widened"_test = [&] {
        auto narrow = users_with({.name = "a", .type = "real", .default_value = "'0.1'"});
        narrow.columns.push_back({.name = "b", .type = "real", .default_value = "0.1"});
        narrow.columns.push_back({.name = "c", .type = "real", .default_value = "'Infinity'"});
        auto wide = narrow;
        for (auto &column : wide.columns | std::views::drop(2)) {
            column.type = "double precision";
        }
        migrate(server, {.from = {narrow},
                         .inserts = insert_users,
                         .to = {wide},
                         .query = "INSERT INTO users (id) VALUES (3) RETURNING a, b, c",
                         .found = {{"0.1", "0.1", "Infinity"}}});
    };

    "a widened identity keeps counting, and a foreign key to it stays"_test = [&] {
        auto old_users = users();
        old_users.columns.front().identity = true;
        auto new_users = old_users;
        new_users.columns.front().type = "bigint";
        auto new_posts = posts();
        new_posts.columns.back().type = "bigint";
        const auto result = migrate(
            server, {.from = {old_users, posts()},
                     .inserts = {"INSERT INTO users (name) VALUES ('Ana'), ('Bia')",
                                 "INSERT INTO posts (id, user_id) VALUES (7, 1)"},
                     .to = {new_users, new_posts},
                     .query = "WITH added AS (INSERT INTO users (name) VALUES ('Caio') RETURNING id) "
                              "SELECT added.id, posts.user_id, (SELECT max(seqmax) FROM pg_sequence WHERE seqrelid = "
                              "pg_get_serial_sequence('users', 'id')::regclass) FROM added, posts",
                     .found = {{"3", "1", "9223372036854775807"}}});
        expect(eq(result.steps_by_hand, 0_ul));
    };

    "nullability and defaults"_test = [&] {
        auto before = users_with({.name = "a", .type = "integer", .not_null = true, .default_value = "1"});
        before.columns.push_back({.name = "b", .type = "integer", .default_value = "1"});
        before.columns.push_back({.name = "c", .type = "integer"});
        auto after = users_with({.name = "a", .type = "integer"});
        after.columns.push_back({.name = "b", .type = "integer", .default_value = "2"});
        after.columns.push_back({.name = "c", .type = "integer", .not_null = true, .default_value = "3"});
        migrate(server, {.from = {before},
                         .inserts = {"INSERT INTO users (id, c) VALUES (1, 9)"},
                         .to = {after},
                         .query = "WITH added AS (INSERT INTO users (id) VALUES (2) RETURNING *) "
                                  "SELECT * FROM users UNION ALL SELECT * FROM added ORDER BY id",
                         .found = {{"1", "NULL", "1", "1", "9"}, {"2", "NULL", "NULL", "2", "3"}}});
    };

    "a column that loses its identity, changes type and becomes nullable"_test = [&] {
        migrate(server, {.from = {users_with({.name = "n", .type = "smallint", .not_null = true, .identity = true})},
                         .inserts = insert_users,
                         .to = {users_with({.name = "n", .type = "bigint", .default_value = "5000000000"})},
                         .query = "SELECT id, n FROM users ORDER BY id",
                         .found = {{"1", "1"}, {"2", "2"}}});
    };

    "constraints added and removed"_test = [&] {
        auto unique_users = users();
        unique_users.unique = {{.columns = {"name"}}};
        auto free_posts = posts();
        free_posts.foreign_keys.clear();
        const rows found{{"1", "Ana", "7"}, {"2", "Bia", "NULL"}};
        const std::string query =
            "SELECT users.*, posts.id FROM users LEFT JOIN posts ON user_id = users.id ORDER BY 1";
        migrate(server, {.from = {users(), free_posts},
                         .inserts = insert_all,
                         .to = {unique_users, posts()},
                         .query = query,
                         .found = found});
        migrate(server, {.from = {unique_users, posts()},
                         .inserts = insert_all,
                         .to = {users(), free_posts},
                         .query = query,
                         .found = found});
    };

    "a statement with a warning fails on rows that do not fit, and changes nothing"_test = [&] {
        const auto old_users = users();
        auto required = users();
        required.columns.back().not_null = true;
        auto unique = users();
        unique.unique = {{.columns = {"name"}}};
        auto referencing = users_with({.name = "boss_id", .type = "integer", .default_value = "9"});
        referencing.foreign_keys = {reference("boss_id", "users", "id")};
        for (const auto &to : {required, unique, referencing}) {
            server.empty();
            const auto initial = generated({}, {.tables = {old_users}});
            server.apply(initial);
            server.run("INSERT INTO users VALUES (1, NULL), (2, 'Bia'), (3, 'Bia')");
            const auto columns = server.run(std::string{columns_query});

            const auto result = generated(initial.contents, {.tables = {to}});
            expect(eq(result.warnings.size(), 1_ul));
            server.run("BEGIN");
            std::string error;
            for (const auto &section : sections_of(result.up_sql)) {
                expect(error.empty());
                error = server.try_run(section.text);
            }
            expect(!error.empty());
            server.run("ROLLBACK");
            expect(columns == server.run(std::string{columns_query}));
        }
    };

    "renames keep the rows, and a renamed column can change type"_test = [&] {
        auto old_users = users_with({.name = "score", .type = "integer"});
        old_users.columns.push_back({.name = "age", .type = "text"});
        old_users.unique = {{.columns = {"score"}}};
        auto people = users_with({.name = "points", .type = "bigint"});
        people.name = named("people");
        people.columns.front().name = "key";
        people.primary_key->columns = {"key"};
        people.columns.push_back({.name = "years", .type = "integer"});
        people.unique = {{.columns = {"points"}}};
        auto new_posts = posts();
        new_posts.foreign_keys = {reference("user_id", "people", "key")};
        const auto result = migrate(
            server, {.from = {old_users, posts()},
                     .inserts = {"INSERT INTO users VALUES (1, 'Ana', 5, '41')", "INSERT INTO posts VALUES (7, 1)"},
                     .to = {people, new_posts},
                     .declared = {.tables = {{.from = named("users"), .to = named("people")}},
                                  .columns = {{.table = named("people"), .from = "id", .to = "key"},
                                              {.table = named("people"), .from = "score", .to = "points"},
                                              {.table = named("people"), .from = "age", .to = "years"}}},
                     .steps = {{"ALTER TABLE people ALTER years TYPE integer USING years::integer"}},
                     .query = "SELECT people.*, posts.id FROM people JOIN posts ON user_id = key",
                     .found = {{"1", "Ana", "5", "41", "7"}}});
        expect(eq(result.contents.tables.at(0).primary_key->name, std::string{"users_pkey"}));
    };

    "drops take only what was dropped"_test = [&] {
        // Two tables that reference each other, a column with a unique constraint and
        // one with a foreign key.
        auto old_posts = posts();
        old_posts.columns.push_back({.name = "slug", .type = "text"});
        old_posts.unique = {{.columns = {"slug"}}};
        auto new_posts = posts();
        new_posts.columns.pop_back();
        new_posts.foreign_keys.clear();
        auto one = users();
        one.name = named("one");
        one.foreign_keys = {reference("id", "two", "id")};
        auto two = users();
        two.name = named("two");
        two.foreign_keys = {reference("id", "one", "id"), reference("id", "users", "id")};
        const auto result = migrate(server, {.from = {users(), old_posts, one, two},
                                             .inserts = {insert_users.front(), "INSERT INTO posts VALUES (7, 1, 'x')"},
                                             .to = {users(), new_posts},
                                             .query = "SELECT users.*, posts.* FROM users, posts ORDER BY 1",
                                             .found = {{"1", "Ana", "7"}, {"2", "Bia", "7"}}});
        expect(eq(result.drops.size(), 4_ul));
    };

    "another order is not a change"_test = [&] {
        auto turned = users();
        std::swap(turned.columns.front(), turned.columns.back());
        const auto result = migrate(server, {.from = {users(), posts()},
                                             .inserts = insert_all,
                                             .to = {posts(), turned},
                                             .query = "SELECT id, name FROM users ORDER BY id",
                                             .found = {{"1", "Ana"}, {"2", "Bia"}}});
        expect(result.changes.empty());
    };

    "a type change by hand, on both sides of a foreign key that stays"_test = [&] {
        auto new_users = users_with({.name = "code", .type = "integer", .default_value = "'0'"});
        auto old_users = new_users;
        old_users.columns.back().type = "text";
        old_users.unique = new_users.unique = {{.columns = {"code"}}};
        auto old_posts = posts();
        old_posts.columns.push_back({.name = "user_code", .type = "text"});
        old_posts.foreign_keys.push_back(reference("user_code", "users", "code"));
        auto new_posts = old_posts;
        new_posts.columns.back().type = "integer";
        const auto result = migrate(
            server, {.from = {old_users, old_posts},
                     .inserts = {"INSERT INTO users VALUES (1, 'Ana', '10')", "INSERT INTO posts VALUES (7, 1, '10')"},
                     .to = {new_users, new_posts},
                     .steps = {{"ALTER TABLE posts DROP CONSTRAINT posts_user_code_fkey",
                                "ALTER TABLE users ALTER code DROP DEFAULT",
                                "ALTER TABLE users ALTER code TYPE integer USING code::integer",
                                "ALTER TABLE posts ALTER user_code TYPE integer USING user_code::integer",
                                "ALTER TABLE users ALTER code SET DEFAULT '0'",
                                "ALTER TABLE posts ADD CONSTRAINT posts_user_code_fkey FOREIGN KEY (user_code) "
                                "REFERENCES users (code)"}},
                     .query = "SELECT users.*, posts.* FROM users JOIN posts ON user_code = code",
                     .found = {{"1", "Ana", "10", "7", "1", "10"}}});
        expect(result.up_sql.contains("foreign key posts_user_code_fkey on"));
    };

    "an identity by hand"_test = [&] {
        auto new_users = users();
        new_users.columns.front().identity = true;
        migrate(server, {.from = {users()},
                         .inserts = insert_users,
                         .to = {new_users},
                         .steps = {{"ALTER TABLE users ALTER id ADD GENERATED BY DEFAULT AS IDENTITY (RESTART 3)"}},
                         .query = "INSERT INTO users (name) VALUES ('Caio') RETURNING id",
                         .found = {{"3"}}});
    };

    "a primary key added and removed by hand"_test = [&] {
        auto without_key = users();
        without_key.primary_key.reset();
        const std::string query = "SELECT * FROM users ORDER BY id";
        const rows found{{"1", "Ana"}, {"2", "Bia"}};
        migrate(server, {.from = {without_key},
                         .inserts = insert_users,
                         .to = {users()},
                         .steps = {{"ALTER TABLE users ADD CONSTRAINT users_pkey PRIMARY KEY (id)"}},
                         .query = query,
                         .found = found});
        migrate(server, {.from = {users()},
                         .inserts = insert_users,
                         .to = {without_key},
                         .steps = {{"ALTER TABLE users DROP CONSTRAINT users_pkey"}},
                         .query = query,
                         .found = found});
    };

    "a unique column becomes the primary key while a foreign key references it"_test = [&] {
        auto old_users = users_with({.name = "code", .type = "text", .not_null = true});
        old_users.unique = {{.columns = {"code"}}};
        auto new_users = old_users;
        new_users.primary_key->columns = {"code"};
        new_users.unique = {{.columns = {"id"}}};
        auto old_posts = posts();
        old_posts.columns.push_back({.name = "user_code", .type = "text"});
        old_posts.foreign_keys.push_back(reference("user_code", "users", "code"));

        const auto initial = generated({}, {.tables = {old_users, old_posts}});
        const auto key =
            generated(initial.contents, {.tables = {new_users, old_posts}}).contents.tables.at(1).primary_key->name;
        const auto result = migrate(
            server,
            {.from = {old_users, old_posts},
             .inserts = {"INSERT INTO users VALUES (1, 'Ana', 'a')", "INSERT INTO posts VALUES (7, 1, 'a')"},
             .to = {new_users, old_posts},
             // The key to users (id) is dropped here. It comes back in a section that the
             // person adds after users_id_key, as the comment says.
             .steps = {{"ALTER TABLE posts DROP CONSTRAINT posts_user_code_fkey, DROP CONSTRAINT posts_user_id_fkey",
                        "ALTER TABLE users DROP CONSTRAINT users_pkey, DROP CONSTRAINT users_code_key",
                        "ALTER TABLE users ADD CONSTRAINT " + key + " PRIMARY KEY (code)",
                        "ALTER TABLE posts ADD CONSTRAINT posts_user_code_fkey FOREIGN KEY (user_code) "
                        "REFERENCES users (code)"}},
             .after = {"ALTER TABLE posts ADD CONSTRAINT posts_user_id_fkey FOREIGN KEY (user_id) "
                       "REFERENCES users (id)"},
             .query = "SELECT users.*, posts.* FROM users JOIN posts ON user_code = code",
             .found = {{"1", "Ana", "a", "7", "1", "a"}}});
        expect(eq(result.steps_by_hand, 1_ul));
        // The unchanged foreign keys are named in the comment, and in no statement.
        expect(!result.up_sql.contains("\"posts\""));
        expect(result.up_sql.contains("--   foreign key posts_user_code_fkey on atlas_generate.posts (user_code) to "
                                      "atlas_generate.users (code)\n"));
        expect(
            result.up_sql.contains("--   foreign key posts_user_id_fkey on atlas_generate.posts (user_id) to "
                                   "atlas_generate.users (id), but only after users_id_key, which is added below\n"));
    };

    "PostgreSQL chooses the same names"_test = [&] {
        // It names the constraints itself here, in the order of rule 30: every table
        // exists first, then come the primary keys and unique constraints, table by table.
        const auto quote = [](std::string_view name) { return atlas::detail::quote_identifier(name); };
        const auto repeated = [](std::string_view text, std::size_t count) {
            std::string result;
            while (count-- > 0) {
                result += text;
            }
            return result;
        };
        const auto t = [&](std::size_t count) { return repeated("t", count); };
        const auto c = [&](std::size_t count) { return repeated("c", count); };
        const auto accents = [&](std::size_t count) { return repeated("\xC3\xA9", count); };
        const auto euros = [&](std::size_t count) { return repeated("\xE2\x82\xAC", count); };
        const auto faces = [&](std::size_t count) { return repeated("\xF0\x9F\x98\x80", count); };
        std::vector<declared_table> declared{
            {"a", "b_c", "b_d"},
            {"a_b", "c", "d"},
            {"a_b_c_key1", "x", "y"},
            {"a_b_d_fkey", "x", "y"},
            {"Mixed \"Case\"", "Ü", "%s"},
            {t(63), c(61) + "z", c(61) + "y"},
            {t(62) + "u", c(61) + "z", c(61) + "y"},
            {t(62) + "v", "z", "y"},
            {t(62) + "w", "z", "y"},
            {accents(31), c(20), c(19) + "y"},
            {accents(30) + "a", accents(31), accents(30) + "y"},
            {accents(30) + "b", accents(31), accents(30) + "y"},
            {"euro", euros(21), euros(20) + "y"},
            {euros(21), "x" + faces(15), "xx" + faces(15)},
            {faces(15), "x" + accents(30), "xx" + accents(30)},
        };
        // Every length around the cuts.
        for (std::size_t size = 26; size <= 32; ++size) {
            for (std::size_t other = 26; other <= 32; ++other) {
                declared.push_back({std::to_string(other) + t(size), c(other) + std::to_string(size), c(other) + "y"});
            }
        }
        std::ranges::sort(declared, {}, &declared_table::name);

        schema source;
        server.empty();
        for (const auto &[name, unique, foreign_key] : declared) {
            source.tables.push_back(
                {.name = named(name),
                 .columns = {{.name = "id", .type = "integer", .not_null = true},
                             {.name = unique, .type = "integer"},
                             {.name = foreign_key, .type = "integer"}},
                 .primary_key = {{.columns = {"id"}}},
                 .unique = {{.columns = {unique}}},
                 .foreign_keys = {reference(foreign_key, name, "id"), reference(foreign_key, name, "id")}});
            server.run("CREATE TABLE " + quote(name) + " (id integer, " + quote(unique) + " integer, " +
                       quote(foreign_key) + " integer)");
        }
        for (const auto &[name, unique, foreign_key] : declared) {
            server.run("ALTER TABLE " + quote(name) + " ADD PRIMARY KEY (id), ADD UNIQUE (" + quote(unique) + ")");
        }
        for (const auto &[name, unique, foreign_key] : declared) {
            const auto add = "ADD FOREIGN KEY (" + quote(foreign_key) + ") REFERENCES " + quote(name);
            server.run("ALTER TABLE " + quote(name) + " " + add + ", " + add);
        }
        const auto expected = server.run(std::string{constraints_query});
        const auto result = generated({}, source);
        expect(eq(shown(expected_constraints(result.contents)), shown(expected)));

        server.empty();
        server.apply(result);
        expect(eq(shown(server.run(std::string{constraints_query})), shown(expected)));
    };

    "the first migration creates what create_schema_sql() creates"_test = [&] {
        const auto storage = atlas::make_schema<generate_mapping_fixture::Book, generate_mapping_fixture::Author>();
        server.empty();
        for (const auto &statement : atlas::create_schema_sql(storage)) {
            server.run(statement);
        }
        const auto columns = server.run(std::string{columns_query});
        const auto constraints = server.run(std::string{constraints_query});

        const auto described = atlas::migrate::describe(storage);
        expect(described.has_value() >> fatal);
        const auto result = generated({}, *described);
        server.empty();
        server.apply(result);
        expect(eq(shown(server.run(std::string{columns_query})), shown(columns)));
        expect(eq(shown(server.run(std::string{constraints_query})), shown(constraints)));
        expect(eq(shown(expected_constraints(result.contents)), shown(constraints)));
    };

    const std::string_view psql = ATLAS_TEST_PSQL;
    if (psql.empty()) {
        skip / "requires psql"_test = [] {};
        return;
    }

    "psql stops at a step by hand and leaves the database unchanged"_test = [&] {
        // The command that SPEC-0010 gives for running a file, and its exit status.
        const auto file = std::filesystem::temp_directory_path() / ("atlas_up_" + std::to_string(::getpid()) + ".sql");
        const auto run_file = [&](const std::string &sql) {
            std::ofstream{file, std::ios::binary} << sql;
            const auto command = "PGOPTIONS='-c search_path=atlas_generate -c client_min_messages=warning' '" +
                                 std::string{psql} + "' -X -q -v ON_ERROR_STOP=1 -1 -d \"$ATLAS_TEST_CONNINFO\" -f '" +
                                 file.string() + "' 2> /dev/null";
            const int status = std::system(command.c_str());
            std::filesystem::remove(file);
            return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
        };

        auto new_users = users();
        new_users.columns.front().type = "bigint";
        new_users.columns.back().type = "integer";
        new_users.columns.push_back({.name = "note", .type = "text"});
        new_users.columns.back().default_value = "E'a;\n:b '' \\\\'";
        new_users.unique = {{.columns = {"name"}}};
        server.empty();
        const auto initial = generated({}, {.tables = {users(), posts()}});
        expect(eq(run_file(initial.up_sql), 0));
        server.run("INSERT INTO users VALUES (1, '10')");
        const auto columns = server.run(std::string{columns_query});

        const auto result = generated(initial.contents, {.tables = {new_users}});
        expect(eq(result.steps_by_hand, 1_ul));
        constexpr int script_error = 3;
        expect(eq(run_file(result.up_sql), script_error));
        expect(eq(shown(server.run(std::string{columns_query})), shown(columns)));
        expect(eq(shown(server.run(std::string{constraints_query})), shown(expected_constraints(initial.contents))));

        // Once the step is written, the same file runs.
        std::string written;
        for (const auto &section : sections_of(result.up_sql)) {
            written += written.empty() ? "" : "-- atlas: next\n";
            written +=
                section.is_by_hand ? "ALTER TABLE users ALTER name TYPE integer USING name::integer;\n" : section.text;
        }
        expect(eq(run_file(written), 0));
        expect(eq(shown(server.run("SELECT * FROM users")), std::string{"1|10|a;\n:b ' \\|\n"}));
        expect(eq(shown(server.run(std::string{constraints_query})), shown(expected_constraints(result.contents))));
    };
};
