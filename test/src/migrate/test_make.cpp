// The `make` command (SPEC-0010, rules 2 and 15 to 26). No test here needs a server.
#include <boost/ut.hpp>

#include "atlas/migrate/generate.hpp"
#include "atlas/migrate/snapshot.hpp"
#include "migrate/history.hpp"
#include "migrations_directory.hpp"

#include <csignal>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <sstream>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <sys/resource.h>

namespace ut = boost::ut;

namespace make_fixture {

using atlas::migrate::column;
using atlas::migrate::schema;
using atlas::migrate::table;
using migrate_test::command_result;
using migrate_test::expect_status;
using migrate_test::migrations_directory;

using words = std::vector<std::string>;

constexpr std::string_view unwritten = "SELECT 'this step is not written yet'::integer;\n";

// A table with an identity primary key and the given columns.
[[nodiscard]] auto table_of(std::string name, std::vector<column> columns = {}) -> table {
    table result{.name = {.schema = "app", .name = std::move(name)},
                 .columns = {{.name = "id", .type = "bigint", .not_null = true, .identity = true}},
                 .primary_key = {{.columns = {"id"}}}};
    result.columns.append_range(std::move(columns));
    return result;
}

const column email{.name = "email", .type = "text"};
const column phone{.name = "phone", .type = "text"};
const column age{.name = "age", .type = "integer"};

[[nodiscard]] auto users(std::vector<column> columns) -> schema {
    return {.tables = {table_of("users", std::move(columns))}};
}

// Writes the first migration.
void initialize(const migrations_directory &directory, const schema &mapping) {
    expect_status(directory.run({"make", "initial"}, mapping), 0);
}

[[nodiscard]] auto snapshot_of(const migrations_directory &directory, const std::string &folder)
    -> atlas::migrate::snapshot {
    using namespace ut;
    auto result = atlas::migrate::read_snapshot(directory.read(folder + "/schema.json"), folder);
    expect(result.has_value() >> fatal);
    return *std::move(result);
}

// Runs a command that must fail and write nothing.
auto expect_refused(const migrations_directory &directory, const words &arguments,
                    const std::expected<schema, atlas::pg::error> &mapping, int status) -> std::string {
    const auto before = directory.files();
    auto result = directory.run(arguments, mapping);
    expect_status(result, status);
    const bool is_unchanged = directory.files() == before;
    ut::expect(is_unchanged) << result.errors;
    return std::move(result.errors);
}

// Lets this process write files of at most this size, as on a disk that gets full.
class file_size_limit {
public:
    explicit file_size_limit(std::size_t bytes) : handler_(std::signal(SIGXFSZ, SIG_IGN)) {
        ::getrlimit(RLIMIT_FSIZE, &before_);
        auto limit = before_;
        limit.rlim_cur = bytes;
        ::setrlimit(RLIMIT_FSIZE, &limit);
    }
    ~file_size_limit() {
        ::setrlimit(RLIMIT_FSIZE, &before_);
        std::ignore = std::signal(SIGXFSZ, handler_);
    }
    file_size_limit(const file_size_limit &) = delete;
    file_size_limit(file_size_limit &&) = delete;
    auto operator=(const file_size_limit &) -> file_size_limit & = delete;
    auto operator=(file_size_limit &&) -> file_size_limit & = delete;

private:
    void (*handler_)(int);
    rlimit before_{};
};

} // namespace make_fixture

ut::suite<"migrate/make"> migrate_make_suite = [] {
    using namespace ut;
    using namespace make_fixture;

    "the first migration creates every table"_test = [] {
        const migrations_directory directory;
        const auto mapping = users({email});
        const auto result = directory.run({"make", "initial"}, mapping);
        expect_status(result, 0);
        expect(result.output.contains("0001_initial")) << result.output;
        expect(result.output.contains("  create table app.users\n")) << result.output;

        const auto expected = atlas::migrate::generate_migration({}, mapping);
        expect(eq(directory.read("0001_initial/up.sql"), expected->up_sql));
        const atlas::migrate::snapshot snapshot{.contents = expected->contents};
        expect(eq(directory.read("0001_initial/schema.json"), *atlas::migrate::write_snapshot(snapshot)));
        expect(eq(directory.read("head"), std::string{"0001_initial\n"}));
        expect(eq(directory.files().size(), 4_ul)); // and nothing else, such as a temporary file
        expect_status(directory.run({"check"}, mapping), 0);
    };

    "make right after make writes nothing"_test = [] {
        const migrations_directory directory;
        const auto mapping = users({email, phone});
        initialize(directory, mapping);
        const auto files = directory.files();
        const auto result = directory.run({"make", "again"}, mapping);
        expect_status(result, 0);
        expect(result.output.contains("no changes")) << result.output;
        // The order of the columns is not a change.
        expect_status(directory.run({"make", "again"}, users({phone, email})), 0);
        const bool is_unchanged = directory.files() == files;
        expect(is_unchanged);
    };

    "an empty mapping needs no migration"_test = [] {
        const migrations_directory directory;
        expect_status(directory.run({"make", "initial"}, schema{}), 0);
        expect(!std::filesystem::exists(directory.path()));
    };

    "the next migration follows the newest one"_test = [] {
        const migrations_directory directory;
        initialize(directory, users({email}));
        const auto mapping = users({email, phone});
        expect_status(directory.run({"check"}, mapping), 1);
        expect_status(directory.run({"make", "add_user_phone"}, mapping), 0);
        expect(eq(directory.read("0002_add_user_phone/up.sql"),
                  std::string{"ALTER TABLE \"app\".\"users\" ADD COLUMN \"phone\" text;\n"}));
        const bool has_parent = snapshot_of(directory, "0002_add_user_phone").parent == "0001_initial";
        expect(has_parent);
        expect(eq(directory.read("head"), std::string{"0002_add_user_phone\n"}));
        expect_status(directory.run({"check"}, mapping), 0);
    };

    "two merged branches are put in order by making one again"_test = [] {
        const migrations_directory directory;
        initialize(directory, users({}));
        expect_status(directory.run({"make", "add_email"}, users({email})), 0);
        const auto up_sql = directory.read("0002_add_email/up.sql");
        const auto snapshot = directory.read("0002_add_email/schema.json");
        directory.remove("0002_add_email");
        directory.write("head", "0001_initial\n");
        expect_status(directory.run({"make", "add_phone"}, users({phone})), 0);
        directory.write("0002_add_email/up.sql", up_sql);
        directory.write("0002_add_email/schema.json", snapshot);

        const auto merged = users({email, phone});
        const auto errors = expect_refused(directory, {"make", "more"}, merged, 1);
        expect(errors.contains("have the same parent")) << errors;
        directory.remove("0002_add_phone");
        directory.write("head", "0002_add_email\n");
        expect_status(directory.run({"make", "add_phone"}, merged), 0);
        expect(eq(directory.read("0003_add_phone/up.sql"),
                  std::string{"ALTER TABLE \"app\".\"users\" ADD COLUMN \"phone\" text;\n"}));
        expect_status(directory.run({"check"}, merged), 0);
    };

    "a folder has at least four digits"_test = [] {
        expect(eq(atlas::migrate::detail::migration_folder(1, "a"), std::string{"0001_a"}));
        expect(eq(atlas::migrate::detail::migration_folder(9999, "a"), std::string{"9999_a"}));
        expect(eq(atlas::migrate::detail::migration_folder(10000, "2"), std::string{"10000_2"}));
    };

    "make stops at files that check refuses"_test = [] {
        const migrations_directory directory;
        initialize(directory, users({email}));
        directory.write("0001_initial/up.sql", "-- atlas: todo\nSELECT 1;\n");
        const auto errors = expect_refused(directory, {"make", "more"}, users({email, phone}), 1);
        expect(eq(errors, std::string{"\"0001_initial/up.sql\", line 1: a step is not written yet\n"}));
    };

    "a mapping that cannot be described stops make"_test = [] {
        const migrations_directory directory;
        const auto errors = expect_refused(
            directory, {"make", "a"},
            std::unexpected(atlas::pg::error{"the mapping is broken", atlas::pg::errc::mapping_failure}), 1);
        expect(eq(errors, std::string{"the mapping is broken\n"}));
    };

    "steps by hand and warnings are printed"_test = [] {
        const migrations_directory directory;
        initialize(directory, users({}));
        auto required = email;
        required.not_null = true;
        const auto mapping = users({required});
        const auto result = directory.run({"make", "add_email"}, mapping);
        expect_status(result, 0);
        expect(result.output.contains("warning: fails if app.users.email is NULL in any row\n")) << result.output;
        expect(result.output.contains("1 step by hand")) << result.output;

        const auto checked = directory.run({"check"}, mapping);
        expect_status(checked, 1);
        expect(eq(checked.errors, std::string{"\"0002_add_email/up.sql\", line 3: a step is not written yet\n"}));
        auto up_sql = directory.read("0002_add_email/up.sql");
        const auto step = up_sql.find("-- atlas: todo");
        up_sql.replace(step, up_sql.find(unwritten) + unwritten.size() - step, "UPDATE app.users SET email = '';\n");
        directory.write("0002_add_email/up.sql", up_sql);
        expect_status(directory.run({"check"}, mapping), 0);
    };
};

ut::suite<"migrate/make: drops and renames"> migrate_make_drops_suite = [] {
    using namespace ut;
    using namespace make_fixture;

    "a drop needs --allow-destructive"_test = [] {
        const migrations_directory directory;
        initialize(directory, {.tables = {table_of("users", {email, age}), table_of("old")}});
        const auto mapping = users({});
        const auto errors = expect_refused(directory, {"make", "clean"}, mapping, 1);
        expect(errors.contains("  column app.users.email\n  column app.users.age\n  table app.old\n")) << errors;
        expect(errors.contains("--allow-destructive")) << errors;
        expect(!errors.contains("--rename")) << errors;

        expect_status(directory.run({"make", "--allow-destructive", "clean"}, mapping), 0);
        expect(directory.read("0002_clean/up.sql").starts_with("-- atlas: destructive\nALTER TABLE"));
        expect_status(directory.run({"check"}, mapping), 0);
    };

    "a drop suggests the renames that fit"_test = [] {
        const migrations_directory directory;
        initialize(directory, {.tables = {table_of("users", {email, age}), table_of("posts", {phone})}});
        const column mail{.name = "mail", .type = "text"};
        const column years{.name = "years", .type = "bigint"};
        auto other_schema = table_of("posts", {phone});
        other_schema.name.schema = "archive";
        const schema mapping{.tables = {table_of("users", {mail, years}), table_of("articles", {phone}),
                                        table_of("others", {age}), other_schema}};
        const auto errors = expect_refused(directory, {"make", "rename"}, mapping, 1);
        expect(errors.ends_with("  --rename-column app.users.email=mail\n  --rename-table app.posts=app.articles\n"))
            << errors;

        // The options that it shows do work.
        expect_refused(directory, {"make", "rename", "--rename-column", "app.users.email=mail"}, mapping, 1);
        const auto result = directory.run({"make", "rename", "--rename-column", "app.users.email=mail",
                                           "--rename-table", "app.posts=app.articles", "--allow-destructive"},
                                          mapping);
        expect_status(result, 0);
        const auto up_sql = directory.read("0002_rename/up.sql");
        expect(up_sql.contains("ALTER TABLE \"app\".\"posts\" RENAME TO \"articles\";\n")) << up_sql;
        expect(up_sql.contains("ALTER TABLE \"app\".\"users\" RENAME COLUMN \"email\" TO \"mail\";\n")) << up_sql;
        expect_status(directory.run({"check"}, mapping), 0);
    };

    "a suggested column belongs to the new name of its table"_test = [] {
        const migrations_directory directory;
        initialize(directory, users({email}));
        const column mail{.name = "mail", .type = "text"};
        const schema mapping{.tables = {table_of("people", {mail})}};
        const auto errors =
            expect_refused(directory, {"make", "people", "--rename-table", "app.users=app.people"}, mapping, 1);
        expect(errors.ends_with("  --rename-column app.people.email=mail\n")) << errors;
        expect_status(directory.run({"make", "people", "--rename-table", "app.users=app.people", "--rename-column",
                                     "app.people.email=mail"},
                                    mapping),
                      0);
        // The constraint keeps its name, as in PostgreSQL.
        expect(eq(snapshot_of(directory, "0002_people").contents.tables.front().primary_key->name,
                  std::string{"users_pkey"}));
    };

    "a suggested option can be pasted into a shell"_test = [] {
        const migrations_directory directory;
        initialize(directory, users({{.name = "first name", .type = "text"}}));
        const auto errors =
            expect_refused(directory, {"make", "a"}, users({{.name = "it's $HOME", .type = "text"}}), 1);
        expect(errors.ends_with("  --rename-column 'app.users.first name=it'\\''s $HOME'\n")) << errors;
    };

    "a suggestion that make would read in another way is left out"_test = [] {
        const migrations_directory directory;
        initialize(directory, users({{.name = "a.b", .type = "text"}}));
        const auto errors = expect_refused(directory, {"make", "a"}, users({email}), 1);
        expect(errors.contains("  column app.users.a.b\n")) << errors;
        expect(!errors.contains("--rename")) << errors;
    };

    "a rename that does not match is refused"_test = [] {
        const migrations_directory directory;
        initialize(directory, users({email}));
        const auto errors =
            expect_refused(directory, {"make", "a", "--rename-column", "app.users.none=phone"}, users({phone}), 1);
        expect(errors.contains("the old name is not in the snapshot")) << errors;
    };
};

ut::suite<"migrate/make: files by hand"> migrate_make_by_hand_suite = [] {
    using namespace ut;
    using namespace make_fixture;

    "--empty writes one step and keeps the schema"_test = [] {
        const migrations_directory directory;
        initialize(directory, users({email, phone}));
        // Another order of columns is not a change, and the snapshot keeps the old one.
        const auto mapping = users({phone, email});
        const auto result = directory.run({"make", "fill_phones", "--empty"}, mapping);
        expect_status(result, 0);
        expect(result.output.contains("1 step by hand")) << result.output;
        expect(eq(directory.read("0002_fill_phones/up.sql"),
                  "-- atlas: todo\n-- Write the statements of this migration.\n" + std::string{unwritten}));
        const auto snapshot = snapshot_of(directory, "0002_fill_phones");
        const bool has_same_tables = snapshot.contents == snapshot_of(directory, "0001_initial").contents;
        expect(has_same_tables);
        const bool has_parent = snapshot.parent == "0001_initial";
        expect(has_parent);
        expect(eq(directory.read("head"), std::string{"0002_fill_phones\n"}));

        expect_status(directory.run({"check"}, mapping), 1);
        directory.write("0002_fill_phones/up.sql", "UPDATE app.users SET phone = '';\n");
        expect_status(directory.run({"check"}, mapping), 0);
    };

    "--empty is refused when the mapping has changes"_test = [] {
        const migrations_directory directory;
        initialize(directory, users({email}));
        const auto errors = expect_refused(directory, {"make", "fill", "--empty"}, users({email, phone}), 1);
        expect(errors.contains("--empty")) << errors;
        expect(errors.contains("  add column app.users.phone\n")) << errors;
    };

    "--manual writes one step that lists every change"_test = [] {
        const migrations_directory directory;
        initialize(directory, users({email}));
        const auto mapping = users({email, phone, {.name = "code", .type = "integer", .not_null = true}});
        const auto result = directory.run({"make", "by_hand", "--manual"}, mapping);
        expect_status(result, 0);
        expect(result.output.contains("1 step by hand")) << result.output;
        // The warnings are about statements that this file does not have.
        expect(!result.output.contains("warning")) << result.output;
        expect(eq(directory.read("0002_by_hand/up.sql"),
                  "-- atlas: todo\n-- Make these changes:\n--   add column app.users.phone\n"
                  "--   add column app.users.code\n" +
                      std::string{unwritten}));
        expect_status(directory.run({"check"}, mapping), 1);
        directory.write("0002_by_hand/up.sql", "SELECT 1;\n");
        expect_status(directory.run({"check"}, mapping), 0);
    };

    "--manual needs --allow-destructive for a drop, and marks the file"_test = [] {
        const migrations_directory directory;
        initialize(directory, users({email}));
        const auto mapping = users({});
        const auto errors = expect_refused(directory, {"make", "by_hand", "--manual"}, mapping, 1);
        expect(errors.contains("  column app.users.email\n")) << errors;
        expect_status(directory.run({"make", "by_hand", "--manual", "--allow-destructive"}, mapping), 0);
        expect(
            eq(directory.read("0002_by_hand/up.sql"), "-- atlas: destructive\n-- atlas: todo\n-- Make these changes:\n"
                                                      "--   drop column app.users.email\n" +
                                                          std::string{unwritten}));
        expect(eq(directory.run({"check"}, mapping).errors,
                  std::string{"\"0002_by_hand/up.sql\", line 2: a step is not written yet\n"}));
    };

    "--manual is refused when the mapping has no changes"_test = [] {
        const migrations_directory directory;
        initialize(directory, users({email}));
        const auto errors = expect_refused(directory, {"make", "by_hand", "--manual"}, users({email}), 1);
        expect(errors.contains("--manual")) << errors;
    };

    "--manual accepts a change that make cannot write"_test = [] {
        const migrations_directory directory;
        initialize(directory, users({}));
        auto noted = email;
        noted.default_value = "'a\n-- atlas: next\nb'";
        const auto errors = expect_refused(directory, {"make", "noted"}, users({noted}), 1);
        expect(errors.contains("\"email\"")) << errors;
        expect_status(directory.run({"make", "noted", "--manual"}, users({noted})), 0);
        directory.write("0002_noted/up.sql", "SELECT 1;\n");
        expect_status(directory.run({"check"}, users({noted})), 0);
    };
};

ut::suite<"migrate/make: command line"> migrate_make_command_line_suite = [] {
    using namespace ut;
    using namespace make_fixture;

    "a wrong command line gives the status 2 and the usage"_test = [] {
        const migrations_directory directory;
        for (const words &arguments : std::vector<words>{
                 {},
                 {""},
                 {"migrate"},
                 {"--help"},
                 {"check", "more"},
                 {"check", "--empty"},
                 {"make"},
                 {"make", "--empty"},
                 {"make", "a", "b"},
                 {"make", ""},
                 {"make", "Add"},
                 {"make", "add-phone"},
                 {"make", "../a"},
                 {"make", "caf\u00e9"},
                 {"make", "a", "--force"},
                 {"make", "a", "--empty", "--manual"},
                 {"make", "a", "--rename-table"},
                 {"make", "a", "--rename-table", "users"},
                 {"make", "a", "--rename-table", "=people"},
                 {"make", "a", "--rename-table", "users="},
                 {"make", "a", "--rename-column"},
                 {"make", "a", "--rename-column", "email=mail"},
                 {"make", "a", "--rename-column", "users.email"},
                 {"make", "a", "--rename-column", ".email=mail"},
                 {"make", "a", "--rename-column", "users.=mail"},
                 {"make", "a", "--rename-column", "users.email="},
             }) {
            const auto errors = expect_refused(directory, arguments, users({}), 2);
            expect(errors.contains("make <name>")) << errors;
        }
        // Also when there is something to fix.
        directory.write("head", "0001_a\n");
        expect_refused(directory, {"make"}, users({}), 2);
    };
};

ut::suite<"migrate/make: failures"> migrate_make_failures_suite = [] {
    using namespace ut;
    using namespace make_fixture;

    "a directory that cannot be created is an error"_test = [] {
        const migrations_directory directory;
        directory.write("file", "");
        std::ostringstream output;
        std::ostringstream errors;
        const words arguments{"make", "initial"};
        expect(eq(atlas::migrate::run_command(arguments, users({}), directory.path("file/migrations"), output, errors),
                  1));
        expect(!errors.str().empty());
        expect(output.str().empty()) << output.str();
    };

    "a folder is never written over something else"_test = [] {
        const migrations_directory directory;
        directory.write("0001_initial", "a file, which check ignores");
        const auto errors = expect_refused(directory, {"make", "initial"}, users({}), 1);
        expect(errors.contains("0001_initial")) << errors;
    };

    "a full disk is an error, and check reports what was left"_test = [] {
        const auto mapping = users({email});
        const auto up_sql = atlas::migrate::generate_migration({}, mapping)->up_sql;
        // First up.sql does not fit, then only schema.json.
        for (const std::size_t limit : {std::size_t{10}, up_sql.size()}) {
            const migrations_directory directory;
            const auto result = [&] {
                const file_size_limit full{limit};
                return directory.run({"make", "initial"}, mapping);
            }();
            expect_status(result, 1);
            expect(result.output.empty()) << result.output;
            expect(result.errors.contains("cannot be written")) << result.errors;
            expect(!std::filesystem::exists(directory.path("head")));
            expect_status(directory.run({"check"}, mapping), 1);
            expect_refused(directory, {"make", "initial"}, mapping, 1);
        }
    };

    "a head that cannot be written keeps the old one, and check reports the new folder"_test = [] {
        const migrations_directory directory;
        initialize(directory, users({email}));
        const auto mapping = users({email, phone});
        std::filesystem::create_symlink(directory.path("nowhere/head"), directory.path("head.new"));
        const auto result = directory.run({"make", "more"}, mapping);
        expect_status(result, 1);
        expect(eq(directory.read("head"), std::string{"0001_initial\n"}));
        expect(eq(directory.run({"check"}, mapping).errors,
                  std::string{"\"head\" names \"0001_initial\", but the newest migration is \"0002_more\"\n"}));
    };
};
