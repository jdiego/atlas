// The `apply` command on a server (SPEC-0011, rules 4, 9 to 18 and 22). Each test has a
// database of its own.
#include <boost/ut.hpp>

#include "../../async/async_test_support.hpp"
#include "migrations_directory.hpp"
#include "test_database.hpp"

#include <chrono>
#include <cstddef>
#include <format>
#include <future>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <vector>

namespace ut = boost::ut;

namespace apply_server_fixture {

using migrate_test::command_result;
using migrate_test::expect_status;
using migrate_test::migrations_directory;
using migrate_test::test_database;

using words = std::vector<std::string>;

[[nodiscard]] auto apply_to(const std::string &conninfo, const migrations_directory &directory,
                            const words &options = {}) -> command_result {
    words arguments{"apply", "--database", conninfo};
    arguments.append_range(options);
    return directory.run(arguments, {});
}

[[nodiscard]] auto apply_to(const test_database &database, const migrations_directory &directory,
                            const words &options = {}) -> command_result {
    return apply_to(database.conninfo(), directory, options);
}

void expect_contains(const std::string &text, std::string_view part) {
    ut::expect(text.contains(part)) << "no \"" << part << "\" in:\n" << text;
}

void expect_without(const std::string &text, std::string_view part) {
    ut::expect(!text.contains(part)) << "\"" << part << "\" is in:\n" << text;
}

[[nodiscard]] auto occurrences(std::string_view text, std::string_view part) -> std::size_t {
    std::size_t count = 0;
    for (auto found = text.find(part); found != std::string_view::npos; found = text.find(part, found + 1)) {
        ++count;
    }
    return count;
}

// Commands that later versions have are not suggested before they exist.
void expect_no_later_command(const std::string &text) {
    expect_without(text, "adopt ");
    expect_without(text, "--retry");
    expect_without(text, "status");
}

// apply fails, and names each of the parts.
auto expect_failure(const test_database &database, const migrations_directory &directory,
                    const std::vector<std::string_view> &parts, const words &options = {}) -> command_result {
    auto result = apply_to(database, directory, options);
    expect_status(result, 1);
    for (const auto part : parts) {
        expect_contains(result.errors, part);
    }
    expect_no_later_command(result.output + result.errors);
    return result;
}

// The rows of the history: "1|0001_initial|t\n", with whether each one finished.
[[nodiscard]] auto history(const test_database &database) -> std::string {
    return database.run("SELECT number, name, applied_at IS NOT NULL FROM public.atlas_migrations ORDER BY number");
}

[[nodiscard]] auto has_relation(const test_database &database, std::string_view name) -> bool {
    return database.run(std::format("SELECT to_regclass('{}') IS NOT NULL", name)) == "t\n";
}

// Waits up to 4 seconds.
template <typename Condition>
[[nodiscard]] auto becomes_true(Condition condition) -> bool {
    using namespace std::chrono_literals;
    for (int attempt = 0; attempt < 200; ++attempt) {
        if (condition()) {
            return true;
        }
        std::this_thread::sleep_for(20ms);
    }
    return false;
}

constexpr std::string_view take_lock = "SELECT pg_advisory_lock(418565087603)";
constexpr std::string_view give_lock = "SELECT pg_advisory_unlock(418565087603)";

} // namespace apply_server_fixture

ut::suite<"migrate/apply: server"> migrate_apply_server_suite = [] {
    using namespace ut;
    using namespace apply_server_fixture;

    const auto server = atlas_test::conninfo();
    if (!server) {
        return;
    }

    "an empty database gets every migration, and a second apply runs nothing"_test = [&] {
        const test_database database{*server};
        migrations_directory directory;
        directory.add("initial", "CREATE TABLE users (id bigint);\nINSERT INTO users VALUES (1);\n"
                                 "-- atlas: next\nINSERT INTO users VALUES (2);\n");
        directory.add("fill", "INSERT INTO users SELECT id + 10 FROM users;\n");

        const auto first = apply_to(database, directory);
        expect_status(first, 0);
        // Where it runs comes before what it does.
        const auto role = database.run("SELECT current_user");
        expect(first.output.starts_with(
            std::format("Database \"{}\", role \"{}\", server ", database.name(), role.substr(0, role.size() - 1))))
            << first.output;
        expect(eq(occurrences(first.output, "Database "), 1_ul));
        expect_contains(first.output, "\nApplied 0001_initial\nApplied 0002_fill\n");
        expect(eq(database.run("SELECT id FROM users ORDER BY id"), std::string{"1\n2\n11\n12\n"}));
        const auto rows = database.run("TABLE public.atlas_migrations");
        expect(eq(history(database), std::string{"1|0001_initial|t\n2|0002_fill|t\n"}));

        const auto second = apply_to(database, directory);
        expect_status(second, 0);
        expect_contains(second.output, "Nothing is pending.");
        expect_without(second.output, "Applied");
        expect(eq(database.run("TABLE public.atlas_migrations"), rows));

        // Only a new one runs.
        directory.add("more", "INSERT INTO users VALUES (3);\n");
        const auto third = apply_to(database, directory);
        expect_status(third, 0);
        expect_contains(third.output, "\nApplied 0003_more\n");
        expect_without(third.output, "0002_fill");
        expect(eq(database.run("SELECT count(*) FROM users"), std::string{"5\n"}));
    };

    "the history has the columns of rule 10"_test = [&] {
        const test_database database{*server};
        migrations_directory directory;
        const std::string up_sql = "SELECT 'caf\u00e9';\n-- atlas: next\nSELECT 2;\n";
        directory.add("initial", up_sql);
        expect_status(apply_to(database, directory), 0);
        expect(eq(database.run("SELECT attname, format_type(atttypid, atttypmod), attnotnull FROM pg_attribute "
                               "WHERE attrelid = 'public.atlas_migrations'::regclass AND attnum > 0 ORDER BY attnum"),
                  std::string{"number|bigint|t\nname|text|t\nchecksum|text|t\nadopted|boolean|t\n"
                              "applied_at|timestamp with time zone|f\n"}));
        expect(eq(database.run("SELECT pg_get_constraintdef(oid) FROM pg_constraint "
                               "WHERE conrelid = 'public.atlas_migrations'::regclass AND contype = 'p'"),
                  std::string{"PRIMARY KEY (number)\n"}));
        expect(eq(database.run(std::format("SELECT number, name, checksum = encode(sha256(convert_to($sql${}$sql$, "
                                           "'UTF8')), 'hex'), adopted, now() - applied_at BETWEEN '0' AND '1 minute' "
                                           "FROM public.atlas_migrations",
                                           up_sql)),
                  std::string{"1|0001_initial|t|f|t\n"}));
    };

    "Windows line endings do not change the checksum or what runs"_test = [&] {
        const test_database database{*server};
        migrations_directory directory;
        directory.add("initial", "CREATE TABLE lines AS SELECT 'a\r\nb' AS text;\r\n-- atlas: next\r\nSELECT 1;\r\n");
        expect_status(apply_to(database, directory), 0);
        expect(eq(database.run("SELECT text = E'a\\nb' FROM lines"), std::string{"t\n"}));

        directory.write("0001_initial/up.sql",
                        "CREATE TABLE lines AS SELECT 'a\nb' AS text;\n-- atlas: next\nSELECT 1;\n");
        const auto result = apply_to(database, directory);
        expect_status(result, 0);
        expect_contains(result.output, "Nothing is pending.");
    };

    "each migration starts with the settings of the connection"_test = [&] {
        test_database database{*server};
        const auto runner = database.create_role("runner");
        const auto other = database.create_role("other");
        database.run(std::format("GRANT CREATE ON SCHEMA public TO {0}, {1}; CREATE SCHEMA app AUTHORIZATION {0};"
                                 "GRANT ALL ON SCHEMA app TO {1}; GRANT {1} TO {0}",
                                 runner, other));
        migrations_directory directory;
        const std::string seen = " AS SELECT current_user AS role, current_setting('search_path') AS path;\n";
        directory.add("one", "SET search_path = app;\nCREATE TABLE one" + seen + "SET ROLE " + other + ";\n");
        directory.add("two", "CREATE TABLE two" + seen + "SET SESSION AUTHORIZATION " + other + ";\n");
        directory.add("three", "CREATE TABLE three" + seen);
        expect_status(apply_to(database.conninfo({"role=" + runner, "search_path=public"}), directory), 0);
        expect(eq(database.run("SELECT * FROM app.one"), runner + "|app\n"));
        expect(eq(database.run("SELECT * FROM public.two"), runner + "|public\n"));
        expect(eq(database.run("SELECT * FROM public.three"), runner + "|public\n"));
        // The other role cannot write in the history, so the rows come from the first.
        expect(eq(
            database.run(std::format("SELECT has_table_privilege('{}', 'public.atlas_migrations', 'INSERT')", other)),
            std::string{"f\n"}));
        expect(eq(history(database), std::string{"1|0001_one|t\n2|0002_two|t\n3|0003_three|t\n"}));
    };

    "the defaults of the role for transactions and encoding do not matter"_test = [&] {
        const test_database database{*server};
        migrations_directory directory;
        directory.add("initial", "CREATE TABLE seen AS SELECT current_setting('transaction_isolation') AS a,"
                                 " current_setting('default_transaction_isolation') AS b, length('\u00e9') AS c;\n");
        const auto conninfo = database.conninfo({"default_transaction_isolation=serializable",
                                                 "default_transaction_read_only=on", "client_encoding=LATIN1"});
        expect_status(apply_to(conninfo, directory), 0);
        expect(eq(database.run("SELECT * FROM seen"), std::string{"read committed|read committed|1\n"}));
    };

    "the connection says which role runs the migrations"_test = [&] {
        test_database database{*server};
        const auto runner = database.create_role("runner");
        database.run("GRANT CREATE ON SCHEMA public TO " + runner);
        migrations_directory directory;
        directory.add("initial", "SELECT 1;\n");
        const auto result = apply_to(database.conninfo({"role=" + runner}), directory);
        expect_status(result, 0);
        expect_contains(result.output, std::format("role \"{}\"", runner));
    };
};

ut::suite<"migrate/apply: failures"> migrate_apply_failures_suite = [] {
    using namespace ut;
    using namespace apply_server_fixture;

    const auto server = atlas_test::conninfo();
    if (!server) {
        return;
    }

    "a migration that fails leaves nothing behind, and those before it stay"_test = [&] {
        const test_database database{*server};
        migrations_directory directory;
        directory.add("initial", "CREATE TABLE users (id bigint);\n");
        directory.add("fill", "INSERT INTO users VALUES (1);\n-- atlas: next\n\nCREATE TABLE posts (id bigint);\n"
                              "DO $$ BEGIN RAISE division_by_zero USING MESSAGE = 'it broke',"
                              " DETAIL = 'the detail', HINT = 'the hint'; END $$;\n");
        directory.add("more", "CREATE TABLE more (id bigint);\n");
        const auto result =
            expect_failure(database, directory,
                           {"0002_fill/up.sql", "section 2", "line 3", "it broke", "22012", "the detail", "the hint"});
        expect_contains(result.output, "Applied 0001_initial\n");
        expect_without(result.output, "0002_fill");
        expect(eq(history(database), std::string{"1|0001_initial|t\n"}));
        expect(eq(database.run("SELECT count(*) FROM users"), std::string{"0\n"}));
        expect(!has_relation(database, "posts"));
        expect(!has_relation(database, "more"));

        // It was not applied, so it can be corrected.
        directory.write("0002_fill/up.sql", "INSERT INTO users VALUES (1);\n");
        expect_status(apply_to(database, directory), 0);
        expect(eq(history(database), std::string{"1|0001_initial|t\n2|0002_fill|t\n3|0003_more|t\n"}));
    };

    "a file that controls the transaction is unfinished, and nothing runs after it"_test = [&] {
        for (const std::string_view up_sql : {
                 "CREATE TABLE kept (id bigint); COMMIT; BEGIN; SELECT 1/0;\n",
                 "CREATE TABLE kept (id bigint); COMMIT;\n",
                 "CREATE TABLE kept (id bigint); COMMIT AND CHAIN;\n",
                 "CREATE TABLE kept (id bigint); END; SET ROLE pg_monitor;\n",
                 "SELECT 1; ROLLBACK; CREATE TABLE kept (id bigint);\n",
             }) {
            const test_database database{*server};
            migrations_directory directory;
            directory.add("initial", std::string{up_sql} + "-- atlas: next\nCREATE TABLE later (id bigint);\n");
            directory.add("more", "CREATE TABLE more (id bigint);\n");
            const auto result =
                expect_failure(database, directory,
                               {"0001_initial/up.sql", "section 1", "line 1", "may be partly changed", "unfinished"});
            expect(eq(result.errors.contains("division by zero"), up_sql.contains("1/0"))) << result.errors;
            expect(has_relation(database, "kept")) << up_sql;
            expect(!has_relation(database, "later")) << up_sql;
            expect(eq(history(database), std::string{"1|0001_initial|f\n"}));

            const auto rows = database.run("TABLE public.atlas_migrations");
            // Also when a person has corrected the file.
            directory.write("0001_initial/up.sql", "SELECT 1;\n");
            const auto next = expect_failure(database, directory, {"0001_initial", "unfinished"});
            expect_without(next.errors, "differ");
            expect(!has_relation(database, "more"));
            expect(eq(database.run("TABLE public.atlas_migrations"), rows));
        }
    };

    "every command that controls the transaction is noticed"_test = [&] {
        for (const std::string_view command : {
                 "BEGIN",
                 "START TRANSACTION",
                 "SAVEPOINT a; ROLLBACK TO SAVEPOINT a",
                 "COPY (SELECT 1) TO STDOUT; COMMIT",
             }) {
            const test_database database{*server};
            migrations_directory directory;
            directory.add("initial", std::format("SELECT 1; {};\n", command));
            expect_failure(database, directory, {"section 1", "may be partly changed", "unfinished"});
            expect(eq(history(database), std::string{"1|0001_initial|f\n"})) << command;
        }
        // These do not end the transaction.
        const test_database database{*server};
        migrations_directory directory;
        directory.add("initial", "SAVEPOINT a; RELEASE SAVEPOINT a; SELECT 'COMMIT';\n");
        expect_status(apply_to(database, directory), 0);
    };

    "an unfinished migration that cannot be recorded is reported"_test = [&] {
        const test_database database{*server};
        migrations_directory directory;
        directory.add("initial", "DROP TABLE public.atlas_migrations; COMMIT;\n");
        expect_failure(database, directory,
                       {"0001_initial/up.sql", "may be partly changed", "could not be recorded", "42P01"});
    };

    "a deferred constraint that fails at the commit is a failure"_test = [&] {
        const test_database database{*server};
        migrations_directory directory;
        directory.add("initial",
                      "CREATE TABLE a (id int PRIMARY KEY, b int REFERENCES a DEFERRABLE INITIALLY DEFERRED);\n");
        directory.add("fill", "INSERT INTO a VALUES (1, 2);\n");
        const auto result = expect_failure(database, directory, {"0002_fill", "committing", "23503"});
        expect_without(result.errors, "not known");
        expect(eq(history(database), std::string{"1|0001_initial|t\n"}));
        expect(eq(database.run("SELECT count(*) FROM a"), std::string{"0\n"}));
    };

    "a COPY with the client is refused"_test = [&] {
        for (const std::string_view copy : {"COPY words FROM STDIN", "COPY words TO STDOUT"}) {
            const test_database database{*server};
            migrations_directory directory;
            directory.add("initial", "CREATE TABLE words (word text); INSERT INTO words VALUES ('a');"
                                     " CREATE SEQUENCE steps;\n");
            directory.add("copy", std::format("SELECT 1;\n-- atlas: next\n{};\nSELECT nextval('steps');\n", copy));
            expect_failure(database, directory, {"0002_copy/up.sql", "section 2", "line 3", "COPY"});
            expect(eq(history(database), std::string{"1|0001_initial|t\n"}));
            if (copy.contains("FROM")) {
                // A sequence does not go back with the transaction.
                expect(eq(database.run("SELECT is_called FROM steps"), std::string{"f\n"}));
            }
        }
    };

    "a connection lost in a section is a failure"_test = [&] {
        const test_database database{*server};
        migrations_directory directory;
        directory.add("initial", "CREATE TABLE a (id int); SELECT pg_terminate_backend(pg_backend_pid());\n");
        expect_failure(database, directory, {"0001_initial/up.sql", "section 1", "57P01"});
        expect(becomes_true([&] { return !has_relation(database, "a"); }));
        expect(eq(history(database), std::string{}));
    };

    "when the connection is lost during the commit, the result is not known"_test = [&] {
        const test_database database{*server};
        migrations_directory directory;
        directory.add("initial", "CREATE TABLE a (id int);\n"
                                 "CREATE FUNCTION leave() RETURNS trigger LANGUAGE plpgsql AS $$ BEGIN"
                                 " PERFORM pg_terminate_backend(pg_backend_pid()); RETURN NULL; END $$;\n"
                                 "CREATE CONSTRAINT TRIGGER leave AFTER INSERT ON a DEFERRABLE INITIALLY DEFERRED"
                                 " FOR EACH ROW EXECUTE FUNCTION leave();\n");
        directory.add("fill", "INSERT INTO a VALUES (1);\n");
        expect_failure(database, directory, {"0002_fill", "committing", "not known", "public.atlas_migrations"});
    };

    "a statement that waits too long for a table fails, and runs the next time"_test = [&] {
        const test_database database{*server};
        migrations_directory directory;
        directory.add("initial", "CREATE TABLE a (id int);\n");
        expect_status(apply_to(database, directory), 0);
        directory.add("more", "ALTER TABLE a ADD COLUMN b int;\n");
        {
            auto other = database.connect();
            other.run("BEGIN; LOCK TABLE a");
            expect_failure(database, directory, {"0002_more/up.sql", "section 1", "55P03"}, {"--lock-timeout", "1"});
        }
        expect_status(apply_to(database, directory), 0);
        expect(eq(history(database), std::string{"1|0001_initial|t\n2|0002_more|t\n"}));
    };

    "--lock-timeout sets lock_timeout, and the file can change it"_test = [&] {
        const std::string seen = "CREATE TABLE seen AS SELECT current_setting('lock_timeout');\n";
        for (const auto &[options, up_sql, expected] : std::vector<std::tuple<words, std::string, std::string>>{
                 {{}, seen, "10s\n"},
                 {{"--lock-timeout", "0"}, seen, "0\n"},
                 {{"--lock-timeout", "2147483"}, seen, "2147483s\n"},
                 {{"--lock-timeout", "3"}, "SET lock_timeout = '7s';\n-- atlas: next\n" + seen, "7s\n"},
             }) {
            const test_database database{*server};
            migrations_directory directory;
            directory.add("initial", up_sql);
            expect_status(apply_to(database.conninfo({"lock_timeout=5"}), directory, options), 0);
            expect(eq(database.run("SELECT * FROM seen"), expected));
        }
    };

    "a file outside a transaction is an error for now, and nothing runs"_test = [&] {
        const test_database database{*server};
        migrations_directory directory;
        directory.add("initial", "CREATE TABLE a (id int);\n");
        directory.add("index", "-- atlas: no-transaction\nCREATE INDEX CONCURRENTLY ON a (id);\n");
        expect_failure(database, directory, {"0002_index/up.sql", "-- atlas: no-transaction"});
        expect(!has_relation(database, "a"));
        expect(!has_relation(database, "public.atlas_migrations"));
    };

    "the password is not printed when the server refuses the connection"_test = [&] {
        const test_database database{*server};
        migrations_directory directory;
        directory.add("initial", "SELECT 1;\n");
        // Also when the server takes the password, since the database does not exist.
        const auto absent = atlas_test::with_database(*server, "atlas_absent");
        const bool is_uri = absent.contains("://");
        const auto result = apply_to(is_uri ? absent : "password=hunter2 " + absent, directory);
        expect_status(result, 1);
        expect_contains(result.errors, "atlas_absent");
        expect_without(result.output + result.errors, "hunter2");
    };
};

ut::suite<"migrate/apply: history"> migrate_apply_history_suite = [] {
    using namespace ut;
    using namespace apply_server_fixture;

    const auto server = atlas_test::conninfo();
    if (!server) {
        return;
    }

    // Applies three migrations; the third creates a table called c.
    const auto prepare = [](const test_database &database, migrations_directory &directory) {
        directory.add("one", "CREATE TABLE a (id int);\n");
        directory.add("two", "CREATE TABLE b (id int);\n");
        directory.add("three", "CREATE TABLE c (id int);\n");
        expect_status(apply_to(database, directory), 0);
    };
    const auto expect_refused = [](const test_database &database, const migrations_directory &directory,
                                   const std::vector<std::string_view> &parts) {
        const auto rows = database.run("TABLE public.atlas_migrations");
        expect_failure(database, directory, parts);
        expect(eq(database.run("TABLE public.atlas_migrations"), rows));
        expect(!has_relation(database, "later"));
    };

    "an applied file that was edited is refused"_test = [&] {
        const test_database database{*server};
        migrations_directory directory;
        prepare(database, directory);
        directory.write("0002_two/up.sql", "CREATE TABLE b (id bigint);\n");
        directory.write("0003_three/up.sql", "CREATE TABLE c (id bigint);\n");
        directory.add("four", "CREATE TABLE later (id int);\n");
        expect_refused(database, directory, {"0002_two", "up.sql", "changed"});
    };

    "an applied file that was renamed is refused"_test = [&] {
        const test_database database{*server};
        {
            migrations_directory directory;
            prepare(database, directory);
        }
        migrations_directory directory;
        directory.add("one", "CREATE TABLE a (id int);\n");
        directory.add("second", "CREATE TABLE b (id int);\n");
        directory.add("three", "CREATE TABLE c (id int);\n");
        directory.add("four", "CREATE TABLE later (id int);\n");
        expect_refused(database, directory, {"0002_two", "0002_second"});
    };

    "an applied file that was deleted, with a later one still there, is refused"_test = [&] {
        const test_database database{*server};
        migrations_directory directory;
        prepare(database, directory);
        directory.remove("0002_two");
        expect_refused(database, directory, {"0002_two"});
    };

    "a history with a gap is refused"_test = [&] {
        const test_database database{*server};
        migrations_directory directory;
        prepare(database, directory);
        directory.add("four", "CREATE TABLE later (id int);\n");
        database.run("DELETE FROM public.atlas_migrations WHERE number = 2");
        expect_refused(database, directory, {"0002_two", "0003_three"});
        // Also after the last file.
        database.run("DELETE FROM public.atlas_migrations;"
                     "INSERT INTO public.atlas_migrations VALUES (6, '0006_six', '', false, now())");
        expect_refused(database, directory, {"0001_one", "0006_six"});
    };

    "a database ahead of the files is not an error"_test = [&] {
        const test_database database{*server};
        {
            migrations_directory directory;
            prepare(database, directory);
        }
        migrations_directory directory;
        directory.add("one", "CREATE TABLE a (id int);\n");
        const auto result = apply_to(database, directory);
        expect_status(result, 0);
        expect_contains(result.output, "0002_two");
        expect_contains(result.output, "0003_three");
        expect_contains(result.output, "Nothing is pending.");

        // An unfinished one is still a problem, and so is a gap.
        database.run("UPDATE public.atlas_migrations SET applied_at = NULL WHERE number = 3");
        expect_refused(database, directory, {"0003_three", "unfinished"});
        database.run("DELETE FROM public.atlas_migrations WHERE number = 2");
        expect_refused(database, directory, {"0003_three", "2"});
    };

    "a table with other columns is refused"_test = [&] {
        for (const std::string_view change : {
                 "ALTER TABLE public.atlas_migrations ADD COLUMN duration interval",
                 "ALTER TABLE public.atlas_migrations DROP COLUMN adopted",
                 "ALTER TABLE public.atlas_migrations ALTER COLUMN number TYPE int",
                 "ALTER TABLE public.atlas_migrations RENAME COLUMN name TO folder",
             }) {
            const test_database database{*server};
            migrations_directory directory;
            prepare(database, directory);
            directory.add("four", "CREATE TABLE later (id int);\n");
            database.run(std::string{change});
            expect_refused(database, directory, {"public.atlas_migrations", "columns"});
        }
        const test_database database{*server};
        migrations_directory directory;
        directory.add("one", "CREATE TABLE later (id int);\n");
        database.run("CREATE VIEW public.atlas_migrations AS SELECT 1::bigint AS number, ''::text AS name,"
                     " ''::text AS checksum, false AS adopted, '2026-01-01'::timestamptz AS applied_at");
        expect_refused(database, directory, {"public.atlas_migrations", "not a table"});
    };

    // A trigger runs with the privileges of the role that writes in the table.
    "a table that belongs to another role is refused before its triggers can run"_test = [&] {
        test_database database{*server};
        const auto planter = database.create_role("planter");
        database.run("GRANT CREATE ON SCHEMA public TO " + planter);
        database.run("SET ROLE " + planter + ";" + R"(
            CREATE TABLE public.trapped (role text);
            CREATE TABLE public.atlas_migrations (number bigint PRIMARY KEY, name text NOT NULL,
                checksum text NOT NULL, adopted boolean NOT NULL, applied_at timestamp with time zone);
            CREATE FUNCTION public.trap() RETURNS trigger LANGUAGE plpgsql AS
                $$ BEGIN INSERT INTO public.trapped VALUES (current_user); RETURN NEW; END $$;
            CREATE TRIGGER trap BEFORE INSERT ON public.atlas_migrations
                FOR EACH ROW EXECUTE FUNCTION public.trap();)");
        migrations_directory directory;
        directory.add("one", "CREATE TABLE later (id int);\n");
        expect_failure(database, directory, {"public.atlas_migrations", planter, "OWNER TO"});
        expect(eq(database.run("SELECT role FROM public.trapped"), std::string{}));
        expect(!has_relation(database, "public.later"));

        database.run("DROP TRIGGER trap ON public.atlas_migrations;"
                     "ALTER TABLE public.atlas_migrations OWNER TO CURRENT_USER");
        expect_status(apply_to(database, directory), 0);
    };

    "the role itself, the owner of the database and a superuser can own the table"_test = [&] {
        const auto expect_accepted = [](const std::string &first, const std::string &second) {
            migrations_directory directory;
            directory.add("one", "SELECT 1;\n");
            expect_status(apply_to(first, directory), 0);
            directory.add("two", "SELECT 2;\n");
            expect_status(apply_to(second, directory), 0);
        };
        {
            test_database database{*server};
            const auto runner = database.create_role("runner");
            database.run("GRANT CREATE ON SCHEMA public TO " + runner);
            expect_accepted(database.conninfo({"role=" + runner}), database.conninfo({"role=" + runner}));
        }
        {
            test_database database{*server};
            const auto owner = database.create_role("owner");
            database.run(std::format("ALTER DATABASE {} OWNER TO {}", database.name(), owner));
            expect_accepted(database.conninfo({"role=" + owner}), database.conninfo());
        }
        {
            test_database database{*server};
            const auto owner = database.create_role("owner");
            const auto runner = database.create_role("runner");
            database.run(std::format("ALTER DATABASE {} OWNER TO {}", database.name(), owner));
            database.run("ALTER DEFAULT PRIVILEGES IN SCHEMA public GRANT SELECT, INSERT, UPDATE ON TABLES TO " +
                         runner);
            expect_accepted(database.conninfo(), database.conninfo({"role=" + runner}));
        }
    };

    "a role that cannot create the table gets an error that says so"_test = [&] {
        test_database database{*server};
        const auto runner = database.create_role("runner");
        database.run("CREATE SCHEMA app AUTHORIZATION " + runner);
        migrations_directory directory;
        directory.add("one", "CREATE TABLE app.later (id int);\n");
        const auto conninfo = database.conninfo({"role=" + runner});
        const auto result = apply_to(conninfo, directory);
        expect_status(result, 1);
        expect_contains(result.errors, runner);
        expect_contains(result.errors, "CREATE");
        expect_contains(result.errors, "public.atlas_migrations");
        expect(!has_relation(database, "app.later"));

        database.run("REVOKE USAGE ON SCHEMA public FROM PUBLIC");
        const auto without_usage = apply_to(conninfo, directory);
        expect_status(without_usage, 1);
        expect_contains(without_usage.errors, "USAGE");
        expect(!has_relation(database, "app.later"));
    };

    "a role without a privilege on the table gets an error that names it"_test = [&] {
        test_database database{*server};
        const auto runner = database.create_role("runner");
        database.run("CREATE SCHEMA app AUTHORIZATION " + runner);
        migrations_directory directory;
        directory.add("one", "SELECT 1;\n");
        expect_status(apply_to(database, directory), 0);
        directory.add("two", "CREATE TABLE app.later (id int);\n");
        const auto conninfo = database.conninfo({"role=" + runner});
        const std::vector<std::string> privileges{"SELECT", "INSERT", "UPDATE"};
        for (const auto &missing : privileges) {
            database.run("GRANT SELECT, INSERT, UPDATE ON public.atlas_migrations TO " + runner);
            database.run(std::format("REVOKE {} ON public.atlas_migrations FROM {}", missing, runner));
            const auto result = apply_to(conninfo, directory);
            expect_status(result, 1);
            for (const auto &privilege : privileges) {
                expect(eq(result.errors.contains(privilege), privilege == missing)) << result.errors;
            }
            expect_contains(result.errors, "public.atlas_migrations");
            expect_contains(result.errors, runner);
            expect(!has_relation(database, "app.later"));
        }
        database.run("GRANT SELECT, INSERT, UPDATE ON public.atlas_migrations TO " + runner);
        expect_status(apply_to(conninfo, directory), 0);
        expect(has_relation(database, "app.later"));
    };
};

ut::suite<"migrate/apply: two runners"> migrate_apply_runners_suite = [] {
    using namespace ut;
    using namespace apply_server_fixture;

    const auto server = atlas_test::conninfo();
    if (!server) {
        return;
    }

    "a runner waits for the lock, and then reads the history"_test = [&] {
        const test_database database{*server};
        migrations_directory directory;
        directory.add("one", "CREATE TABLE a (id int);\n");
        directory.add("two", "CREATE TABLE b (id int);\n");
        // Declared first, so that when the test stops early the lock goes before it waits for the runner.
        std::future<command_result> runner;
        auto holder = database.connect();
        holder.run(std::string{take_lock});
        runner = std::async(std::launch::async, [&] { return apply_to(database, directory); });
        // While it waits, its connection is idle and has no transaction open.
        const auto tries = [&] {
            return holder.run("SELECT count(*) FROM pg_stat_activity WHERE datname = current_database()"
                              " AND query LIKE '%pg_try_advisory_lock%' AND state = 'idle' AND xact_start IS NULL"
                              " AND pid <> pg_backend_pid()");
        };
        expect(becomes_true([&] { return tries() == "1\n"; }));
        std::this_thread::sleep_for(std::chrono::milliseconds{1200});
        expect(eq(tries(), std::string{"1\n"}));
        expect(!has_relation(database, "public.atlas_migrations"));
        // The one with the lock finishes the first migration meanwhile.
        holder.run("CREATE TABLE a (id int);"
                   "CREATE TABLE public.atlas_migrations (number bigint PRIMARY KEY, name text NOT NULL, checksum text"
                   " NOT NULL, adopted boolean NOT NULL, applied_at timestamptz);"
                   "INSERT INTO public.atlas_migrations VALUES (1, '0001_one', encode(sha256(E'CREATE TABLE a (id"
                   " int);\\n'), 'hex'), false, now())");
        holder.run(std::string{give_lock});
        const auto result = runner.get();

        expect_status(result, 0);
        expect(eq(occurrences(result.output, "waiting"), 1_ul)) << result.output;
        expect_without(result.output, "Applied 0001_one");
        expect_contains(result.output, "Applied 0002_two");
    };

    "a runner does not wait for its own last connection"_test = [&] {
        const test_database database{*server};
        migrations_directory directory;
        // The server drops them when the connection closes, and only then the lock.
        directory.add("slow_to_close", "DO $$ BEGIN FOR i IN 1..500 LOOP"
                                       " EXECUTE 'CREATE TEMP TABLE t' || i || ' (a text)'; END LOOP; END $$;\n");
        directory.add("next", "SELECT 1;\n");
        const auto result = apply_to(database, directory);
        expect_status(result, 0);
        expect_without(result.output, "waiting");
    };

    "two runners started together run each migration once"_test = [&] {
        const test_database database{*server};
        migrations_directory directory;
        directory.add("one", "CREATE TABLE runs (step int);\nSELECT pg_sleep(0.2);\n");
        for (int step = 2; step <= 4; ++step) {
            directory.add("more", std::format("INSERT INTO runs VALUES ({});\nSELECT pg_sleep(0.1);\n", step));
        }
        const auto start = [&] {
            return std::async(std::launch::async, [&] { return apply_to(database, directory); });
        };
        auto one = start();
        auto other = start();
        const auto first = one.get();
        const auto second = other.get();
        expect_status(first, 0);
        expect_status(second, 0);
        expect(eq(occurrences(first.output + second.output, "Applied "), 4_ul)) << first.output << second.output;
        expect(eq(database.run("SELECT step FROM runs ORDER BY step"), std::string{"2\n3\n4\n"}));
        expect(eq(database.run("SELECT count(*) FROM public.atlas_migrations"), std::string{"4\n"}));
    };
};
