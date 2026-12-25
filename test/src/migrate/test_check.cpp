// The `check` command (SPEC-0010, rules 31 to 33). No test here needs a server.
#include <boost/ut.hpp>

#include "atlas/migrate/generate.hpp"
#include "atlas/migrate/snapshot.hpp"
#include "migrations_directory.hpp"

#include <expected>
#include <filesystem>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ut = boost::ut;

namespace check_fixture {

using atlas::migrate::column;
using atlas::migrate::schema;
using atlas::migrate::table;
using migrate_test::expect_status;
using migrate_test::migrations_directory;

// app.users (id), with a primary key on id.
[[nodiscard]] auto users() -> table {
    return {.name = {.schema = "app", .name = "users"},
            .columns = {{.name = "id", .type = "bigint", .not_null = true}},
            .primary_key = {{.columns = {"id"}}}};
}

[[nodiscard]] auto mapping(std::vector<column> extra = {}) -> schema {
    auto result = users();
    result.columns.append_range(std::move(extra));
    return {.tables = {std::move(result)}};
}

[[nodiscard]] auto snapshot_text(std::optional<std::string> parent, const schema &source = mapping()) -> std::string {
    using namespace ut;
    const auto migration = atlas::migrate::generate_migration({}, source);
    expect(migration.has_value() >> fatal);
    const auto text = atlas::migrate::write_snapshot({.parent = std::move(parent), .contents = migration->contents});
    expect(text.has_value() >> fatal);
    return *text;
}

// Writes a migration that is valid if its parent is.
void add(const migrations_directory &directory, const std::string &folder, std::optional<std::string> parent) {
    directory.write(folder + "/up.sql", "SELECT 1;\n");
    directory.write(folder + "/schema.json", snapshot_text(std::move(parent)));
}

// Three migrations; the newest one has the schema of mapping().
void write_history(const migrations_directory &directory) {
    add(directory, "0001_initial", std::nullopt);
    add(directory, "0002_fill", "0001_initial");
    add(directory, "0003_more", "0002_fill");
    directory.write("head", "0003_more\n");
}

[[nodiscard]] auto check(const migrations_directory &directory, const schema &source = mapping())
    -> migrate_test::command_result {
    return directory.run({"check"}, source);
}

void expect_problem(const migrations_directory &directory, std::string_view problem) {
    const auto before = directory.files();
    const auto result = check(directory);
    expect_status(result, 1);
    ut::expect(ut::eq(result.errors, std::string{problem}));
    const bool is_unchanged = directory.files() == before;
    ut::expect(is_unchanged);
}

} // namespace check_fixture

ut::suite<"migrate/check"> migrate_check_suite = [] {
    using namespace ut;
    using namespace check_fixture;

    "without migrations it passes only if the mapping has no tables"_test = [] {
        const migrations_directory directory;
        expect_status(check(directory, {}), 0);
        const auto result = check(directory);
        expect_status(result, 1);
        expect(result.errors.contains("create table app.users"));

        // The same when the directory exists, whatever files are in it.
        directory.write("README.md", "How to write a migration");
        expect_status(check(directory, {}), 0);
        expect_status(check(directory), 1);
    };

    "a valid history with the schema of the mapping passes"_test = [] {
        const migrations_directory directory;
        write_history(directory);
        directory.write(".DS_Store", "\0");
        directory.write("0002_fill/notes.txt", "");
        expect_status(check(directory), 0);
        // What an editor on Windows can do.
        directory.write("0002_fill/up.sql", "-- one\r\nSELECT 1;\r\n-- atlas: next\r\n\r\nSELECT 2");
        directory.write("head", "0003_more\r\n");
        expect_status(check(directory), 0);
        directory.write("head", "0003_more");
        expect_status(check(directory), 0);
    };

    "a change without a migration is listed"_test = [] {
        const migrations_directory directory;
        write_history(directory);
        const auto result = check(directory, mapping({{.name = "phone", .type = "text"}}));
        expect_status(result, 1);
        expect(result.errors.contains("  add column app.users.phone\n")) << result.errors;
        // Also a change that make cannot write.
        const auto refused =
            check(directory, mapping({{.name = "phone", .type = "text", .default_value = "'a\n-- atlas: next\nb'"}}));
        expect_status(refused, 1);
        expect(refused.errors.contains("  add column app.users.phone\n")) << refused.errors;
    };

    "a mapping that cannot be described fails, after the files"_test = [] {
        const migrations_directory directory;
        const std::expected<schema, atlas::pg::error> broken =
            std::unexpected(atlas::pg::error{"table \"a\": is broken", atlas::pg::errc::mapping_failure});
        const auto result = directory.run({"check"}, broken);
        expect_status(result, 1);
        expect(eq(result.errors, std::string{"table \"a\": is broken\n"}));
        directory.write("head", "0001_initial\n");
        expect(directory.run({"check"}, broken).errors.starts_with("\"head\" names \"0001_initial\""));
    };

    "up.sql is checked in every migration"_test = [] {
        const migrations_directory directory;
        write_history(directory);
        directory.write("0002_fill/up.sql", "SELECT 1;\n-- atlas: nxt\nSELECT 2;\n");
        directory.write("0003_more/up.sql", "-- done\ncommit;\n");
        expect_problem(directory, "\"0002_fill/up.sql\", line 2: unknown instruction \"-- atlas: nxt\"\n"
                                  "\"0003_more/up.sql\", line 1: section 1 starts with COMMIT, but up.sql cannot "
                                  "control the transaction\n");
        directory.write("0002_fill/up.sql", "SELECT 1;\n-- atlas: no-transaction\n");
        directory.write("0003_more/up.sql", "-- atlas: todo\nSELECT 1;\n");
        expect_problem(directory, "\"0002_fill/up.sql\", line 2: \"-- atlas: no-transaction\" must come before the "
                                  "first statement\n"
                                  "\"0003_more/up.sql\", line 1: a step is not written yet\n");
        directory.write("0002_fill/up.sql", "-- atlas: no-transaction\nVACUUM;\n-- atlas: next\nVACUUM;\n");
        directory.write("0003_more/up.sql", "");
        expect_problem(directory, "\"0002_fill/up.sql\", line 1: a file with \"-- atlas: no-transaction\" must have "
                                  "one section, not 2\n"
                                  "\"0003_more/up.sql\", line 1: section 1 has no statement\n");
    };

    "schema.json is checked in every migration"_test = [] {
        const migrations_directory directory;
        write_history(directory);
        auto text = snapshot_text("0001_initial");
        text.replace(text.find("postgresql"), std::string_view{"postgresql"}.size(), "mysql");
        directory.write("0002_fill/schema.json", text);
        directory.write("0003_more/schema.json", "{");
        const auto result = check(directory);
        expect_status(result, 1);
        expect(result.errors.starts_with("snapshot \"0002_fill/schema.json\", line 3: it is for \"mysql\""));
        expect(result.errors.contains("\nsnapshot \"0003_more/schema.json\", line 1: "));
    };

    "a newest snapshot whose constraints refer to nothing fails"_test = [] {
        const migrations_directory directory;
        write_history(directory);
        auto text = snapshot_text("0002_fill");
        text.replace(text.find("[\"id\"]"), 6, "[\"no\"]");
        directory.write("0003_more/schema.json", text);
        expect_problem(directory, "\"0003_more/schema.json\": table \"app.users\": a constraint is on column \"no\", "
                                  "which does not exist\n");
    };

    "a missing file is reported"_test = [] {
        const migrations_directory directory;
        write_history(directory);
        directory.remove("0002_fill/up.sql");
        directory.remove("0003_more/schema.json");
        expect_problem(directory, "\"0002_fill/up.sql\" is missing\n\"0003_more/schema.json\" is missing\n");
        std::filesystem::create_directories(directory.path("0002_fill/up.sql"));
        directory.write("0003_more/schema.json", snapshot_text("0002_fill"));
        expect_problem(directory, "\"0002_fill/up.sql\" is not a file\n");
    };

    "a folder must follow the names of make"_test = [] {
        for (const std::string name : {"notes", "0004-dash", "0004_Upper", "0004_", "004_short", "0004", "_0004_a",
                                       "0004_caf\u00e9", "99999999999999999999999_large"}) {
            const migrations_directory directory;
            write_history(directory);
            std::filesystem::create_directories(directory.path(name));
            expect_problem(directory, "the folder \"" + name + "\" is not named like \"0001_add_users\"\n");
        }
    };

    "two migrations with one parent are reported"_test = [] {
        // What two merged branches leave.
        const migrations_directory directory;
        write_history(directory);
        add(directory, "0003_other", "0002_fill");
        expect_problem(directory, "\"0003_more\" and \"0003_other\" have the same parent, \"0002_fill\"\n");
        add(directory, "0003_other", std::nullopt);
        const auto result = check(directory);
        expect_status(result, 1);
        expect(result.errors.starts_with("\"0001_initial\" and \"0003_other\" have no parent, but only the first "
                                         "migration can\n"))
            << result.errors;
    };

    "a missing parent is reported"_test = [] {
        const migrations_directory directory;
        write_history(directory);
        directory.remove("0002_fill");
        expect_problem(directory, "\"0003_more\" has the parent \"0002_fill\", which does not exist\n");
        directory.remove("0001_initial");
        expect_problem(directory, "\"0003_more\" has the parent \"0002_fill\", which does not exist\n");
    };

    "numbers must follow each other"_test = [] {
        const migrations_directory directory;
        add(directory, "0001_initial", std::nullopt);
        add(directory, "0003_more", "0001_initial");
        directory.write("head", "0003_more\n");
        expect_problem(directory, "\"0003_more\" follows \"0001_initial\", so its number must be 0002\n");

        const migrations_directory second;
        add(second, "0000_initial", std::nullopt);
        second.write("head", "0000_initial\n");
        expect_problem(second, "\"0000_initial\" is the first migration, so its number must be 0001\n");

        const migrations_directory itself;
        add(itself, "0001_loop", "0001_loop");
        itself.write("head", "0001_loop\n");
        expect_problem(itself, "\"0001_loop\" follows \"0001_loop\", so its number must be 0002\n");
    };

    "head must name the newest migration"_test = [] {
        const migrations_directory directory;
        write_history(directory);
        directory.remove("head");
        expect_problem(directory, "\"head\" is missing; the newest migration is \"0003_more\"\n");
        directory.write("head", "0002_fill\n");
        expect_problem(directory, "\"head\" names \"0002_fill\", but the newest migration is \"0003_more\"\n");
        directory.write("head", "");
        expect_problem(directory, "\"head\" names \"\", but the newest migration is \"0003_more\"\n");
        directory.remove("head");
        std::filesystem::create_directories(directory.path("head"));
        expect_problem(directory, "\"head\" is not a file\n");

        const migrations_directory empty;
        empty.write("head", "0001_initial\n");
        const auto result = check(empty, {});
        expect_status(result, 1);
        expect(eq(result.errors, std::string{"\"head\" names \"0001_initial\", but there are no migrations\n"}));
    };

    "a directory that cannot be read is an error"_test = [] {
        const migrations_directory directory;
        directory.write("migrations", "a file");
        const auto path = directory.path("migrations");
        std::ostringstream output;
        std::ostringstream errors;
        const std::vector<std::string> arguments{"check"};
        expect(eq(atlas::migrate::run_command(arguments, schema{}, path, output, errors), 1));
        expect(errors.str().contains("is not a directory")) << errors.str();
    };

    "after 9999 migrations the numbers get longer"_test = [] {
        // Only the last ones exist, so the parent of the first of them is missing. The
        // rest of the order must still be right: 10000 comes after 9999.
        const migrations_directory directory;
        add(directory, "9999_a", "9998_a");
        add(directory, "10000_b", "9999_a");
        directory.write("head", "10000_b\n");
        expect_problem(directory, "\"9999_a\" has the parent \"9998_a\", which does not exist\n");
    };
};
