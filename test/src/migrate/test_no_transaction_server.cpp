// `apply` with a file that runs outside a transaction, and `apply --retry` (SPEC-0011,
// rules 19 to 21, and what rules 8, 13, 14, 17, 18, 20 and 22 say about them). Each test
// has a database of its own.
#include <boost/ut.hpp>

#include "../../async/async_test_support.hpp"
#include "migrations_directory.hpp"
#include "server_test_support.hpp"
#include "test_database.hpp"

#include <chrono>
#include <format>
#include <future>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace ut = boost::ut;

namespace no_transaction_fixture {

using namespace migrate_test;

// A file that runs outside a transaction.
[[nodiscard]] auto alone(std::string_view statement) -> std::string {
    return std::format("-- atlas: no-transaction\n{}\n", statement);
}

// A table with rows, two of them the same.
constexpr std::string_view create_table = "CREATE TABLE a (id int);\nINSERT INTO a VALUES (1), (2), (2);\n";
constexpr std::string_view create_index = "CREATE INDEX CONCURRENTLY a_id ON a (id);";
constexpr std::string_view create_unique_index = "CREATE UNIQUE INDEX CONCURRENTLY a_id ON a (id);";

[[nodiscard]] auto retry(const test_database &database, const migrations_directory &directory,
                         const std::string &migration) -> command_result {
    return apply_to(database, directory, {"--retry", migration});
}

void expect_failed(const command_result &result, const std::vector<std::string_view> &parts) {
    expect_status(result, 1);
    for (const auto part : parts) {
        expect_contains(result.errors, part);
    }
}

// Rule 20.
void expect_ways_out(const command_result &result, std::string_view folder) {
    expect_failed(result, {"unfinished", "cannot know", std::format("apply --retry {}", folder),
                           std::format("adopt {}", folder)});
    expect_without(result.errors, "Nothing of this migration was applied");
}

void expect_pending(const command_result &result) {
    expect_status(result, 1);
    expect_without(result.errors, "unfinished");
    expect_without(result.errors, "--retry");
}

// The checksum in the history of the migration with this number.
[[nodiscard]] auto checksum(const test_database &database, int number) -> std::string {
    return database.run(std::format("SELECT checksum FROM public.atlas_migrations WHERE number = {}", number));
}

// Whether each index of the table a is valid.
[[nodiscard]] auto indexes(const test_database &database) -> std::string {
    return database.run("SELECT indisvalid FROM pg_index WHERE indrelid = 'a'::regclass");
}

// Runs a statement before the row of a migration changes or is added.
void before_record(const test_database &database, std::string_view event, std::string_view statement) {
    database.run(std::format("CREATE FUNCTION public.on_record() RETURNS trigger LANGUAGE plpgsql"
                             " AS $$ BEGIN {}; RETURN NEW; END $$;"
                             "CREATE TRIGGER on_record BEFORE {} ON public.atlas_migrations"
                             " FOR EACH ROW EXECUTE FUNCTION public.on_record()",
                             statement, event));
}

// Runs a statement in the commit that follows such a change.
void on_commit(const test_database &database, std::string_view event, std::string_view statement) {
    database.run(std::format("CREATE FUNCTION public.on_commit() RETURNS trigger LANGUAGE plpgsql"
                             " AS $$ BEGIN {}; RETURN NULL; END $$;"
                             "CREATE CONSTRAINT TRIGGER on_commit AFTER {} ON public.atlas_migrations"
                             " DEFERRABLE INITIALLY DEFERRED FOR EACH ROW EXECUTE FUNCTION public.on_commit()",
                             statement, event));
}

constexpr std::string_view leave = "PERFORM pg_terminate_backend(pg_backend_pid())";

} // namespace no_transaction_fixture

ut::suite<"migrate/apply: outside a transaction"> migrate_no_transaction_suite = [] {
    using namespace ut;
    using namespace no_transaction_fixture;

    const auto server = atlas_test::conninfo();
    if (!server) {
        return;
    }

    "a file runs outside a transaction, between two that run in one"_test = [&] {
        const test_database database{*server};
        migrations_directory directory;
        directory.add("initial", create_table);
        directory.add("index", alone(create_index));
        directory.add("more", "INSERT INTO a VALUES (3);\n");
        const auto result = apply_to(database, directory);
        expect_status(result, 0);
        expect_contains(result.output, "\nApplied 0001_initial\nApplied 0002_index\nApplied 0003_more\n");
        expect_without(result.output, "waiting");
        expect(eq(indexes(database), std::string{"t\n"}));
        expect(eq(database.run("SELECT number, name, adopted, now() - applied_at BETWEEN '0' AND '1 minute'"
                               " FROM public.atlas_migrations ORDER BY number"),
                  std::string{"1|0001_initial|f|t\n2|0002_index|f|t\n3|0003_more|f|t\n"}));
        // The checksum is the one that the next command compares.
        const auto second = apply_to(database, directory);
        expect_status(second, 0);
        expect_contains(second.output, "Nothing is pending.");
    };

    "the defaults of the role for transactions do not matter"_test = [&] {
        const test_database database{*server};
        migrations_directory directory;
        directory.add("initial", create_table);
        directory.add("index", alone(create_index));
        directory.add("seen", alone("CREATE TABLE seen AS SELECT current_setting('transaction_isolation');"));
        const auto conninfo =
            database.conninfo({"default_transaction_isolation=serializable", "default_transaction_read_only=on"});
        expect_status(apply_to(conninfo, directory), 0);
        expect(eq(indexes(database), std::string{"t\n"}));
        expect(eq(database.run("SELECT * FROM seen"), std::string{"read committed\n"}));
        expect(eq(history(database), std::string{"1|0001_initial|t\n2|0002_index|t\n3|0003_seen|t\n"}));
    };

    "no timeout can stop the statement"_test = [&] {
        const test_database database{*server};
        migrations_directory directory;
        directory.add("seen", alone("CREATE TABLE seen AS SELECT name, setting FROM pg_settings WHERE name IN"
                                    " ('lock_timeout', 'statement_timeout', 'transaction_timeout');"));
        const auto conninfo =
            database.conninfo({"lock_timeout=50s", "statement_timeout=51s", "transaction_timeout=52s"});
        expect_status(apply_to(conninfo, directory, {"--lock-timeout", "7"}), 0);
        const std::string transaction_timeout =
            database.run("SELECT current_setting('server_version_num')::int >= 170000") == "t\n"
                ? "transaction_timeout|0\n"
                : "";
        expect(eq(database.run("SELECT * FROM seen ORDER BY name"),
                  "lock_timeout|0\nstatement_timeout|0\n" + transaction_timeout));
    };

    // The other connection has the role and the settings of the connection string.
    "what the statement does to its session does not reach the history"_test = [&] {
        test_database database{*server};
        const auto runner = database.create_role("runner");
        const auto other = database.create_role("other");
        database.run(std::format("GRANT CREATE ON SCHEMA public TO {0}; GRANT {1} TO {0}", runner, other));
        migrations_directory directory;
        directory.add("role", alone(std::format("SET ROLE {};", other)));
        directory.add("read_only", alone("SET default_transaction_read_only = on;"));
        directory.add("next", "CREATE TABLE b AS SELECT current_user AS role;\n");
        expect_status(apply_to(database.conninfo({"role=" + runner}), directory), 0);
        expect(eq(database.run("SELECT role FROM b"), runner + "\n"));
        expect(eq(history(database), std::string{"1|0001_role|t\n2|0002_read_only|t\n3|0003_next|t\n"}));
    };

    "the time is written on another connection, while the first one has the lock"_test = [&] {
        const test_database database{*server};
        migrations_directory directory;
        directory.add("initial", create_table);
        expect_status(apply_to(database, directory), 0);
        database.run("CREATE TABLE holders (is_other boolean)");
        before_record(
            database, "UPDATE",
            "INSERT INTO public.holders SELECT pid <> pg_backend_pid() FROM pg_locks"
            " WHERE locktype = 'advisory' AND granted AND ((classid::bigint << 32) | objid::bigint)"
            " = 418565087603 AND database = (SELECT oid FROM pg_database WHERE datname = current_database())");
        directory.add("index", alone(create_index));
        expect_status(apply_to(database, directory), 0);
        expect(eq(database.run("SELECT is_other FROM holders"), std::string{"t\n"}));
    };
};

ut::suite<"migrate/apply: failures outside a transaction"> migrate_no_transaction_failures_suite = [] {
    using namespace ut;
    using namespace no_transaction_fixture;

    const auto server = atlas_test::conninfo();
    if (!server) {
        return;
    }

    "a file that PostgreSQL cannot parse as one statement runs nothing and stays pending"_test = [&] {
        for (const std::string_view statements :
             {"CREATE TABLE b (id int); CREATE TABLE c (id int);", "CREATE TABLE b (id int); SELECT 1/0;",
              "CREATE TABLE b (id int) oops;"}) {
            const test_database database{*server};
            migrations_directory directory;
            directory.add("initial", create_table);
            directory.add("alone", alone(statements));
            const auto result = apply_to(database, directory);
            expect_pending(result);
            expect_failed(
                result, {"0002_alone/up.sql", "section 1", "line 1", "42601", "Nothing of this migration was applied"});
            expect_without(result.errors, "adopt");
            expect(!has_relation(database, "b"));
            expect(!has_relation(database, "c"));
            expect(eq(history(database), std::string{"1|0001_initial|t\n"}));

            directory.write("0002_alone/up.sql", alone("CREATE TABLE b (id int);"));
            expect_status(apply_to(database, directory), 0);
            expect(eq(history(database), std::string{"1|0001_initial|t\n2|0002_alone|t\n"}));
        }
        // Only for the first one can it be that the tables were already there.
        const test_database database{*server};
        migrations_directory directory;
        directory.add("alone", alone("VACUUM; VACUUM;"));
        const auto result = apply_to(database, directory);
        expect_pending(result);
        expect_contains(result.errors, "adopt <migration>");
        expect(eq(history(database), std::string{}));
    };

    "a migration that cannot be recorded first does not run, and stays pending"_test = [&] {
        const test_database database{*server};
        migrations_directory directory;
        directory.add("initial", create_table);
        expect_status(apply_to(database, directory), 0);
        before_record(database, "INSERT", "RAISE EXCEPTION 'not today'");
        directory.add("index", alone(create_index));
        const auto result = apply_to(database, directory);
        expect_pending(result);
        expect_failed(result, {"0002_index", "history", "not today"});
        expect(eq(indexes(database), std::string{}));
        expect(eq(history(database), std::string{"1|0001_initial|t\n"}));
    };

    "when the connection is lost while it is recorded, the statement does not run"_test = [&] {
        const test_database database{*server};
        migrations_directory directory;
        directory.add("initial", create_table);
        expect_status(apply_to(database, directory), 0);
        on_commit(database, "INSERT", leave);
        directory.add("index", alone(create_index));
        expect_failed(apply_to(database, directory), {"0002_index", "committing", "not known", "status"});
        expect(eq(indexes(database), std::string{}));
    };

    "a statement that fails is unfinished, and the next apply runs nothing"_test = [&] {
        const test_database database{*server};
        migrations_directory directory;
        directory.add("initial", create_table);
        directory.add("index", alone(create_unique_index));
        directory.add("more", "CREATE TABLE later (id int);\n");
        const auto result = apply_to(database, directory);
        expect_ways_out(result, "0002_index");
        expect_failed(result, {"0002_index/up.sql", "section 1", "line 1", "23505", "(id)=(2)"});
        expect_contains(result.output, "Applied 0001_initial\n");
        expect_without(result.output, "Applied 0002_index");
        expect(eq(indexes(database), std::string{"f\n"})); // what it left
        expect(eq(history(database), std::string{"1|0001_initial|t\n2|0002_index|f\n"}));

        const auto rows = database.run("TABLE public.atlas_migrations");
        expect_ways_out(apply_to(database, directory), "0002_index");
        expect_ways_out(run_on(database, directory, {"plan"}), "0002_index");
        expect_ways_out(run_on(database, directory, {"status"}), "0002_index");
        expect(eq(database.run("TABLE public.atlas_migrations"), rows));
        expect(!has_relation(database, "later"));

        // A person finishes it by hand.
        database.run("DROP INDEX a_id; DELETE FROM a WHERE id = 2");
        database.run(std::string{create_unique_index});
        expect_status(run_on(database, directory, {"adopt", "0002_index"}), 0);
        const auto next = apply_to(database, directory);
        expect_status(next, 0);
        expect_contains(next.output, "\nApplied 0003_more\n");
        expect_without(next.output, "0002_index");
        expect(eq(history(database), std::string{"1|0001_initial|t\n2|0002_index|t\n3|0003_more|t\n"}));
    };

    "a statement that controls the transaction is unfinished"_test = [&] {
        // check only looks at the first word. PostgreSQL gives the second one the tag
        // ROLLBACK, because there is no transaction to prepare.
        for (const std::string_view statement : {"; BEGIN;", "PREPARE TRANSACTION 'x';"}) {
            const test_database database{*server};
            migrations_directory directory;
            directory.add("initial", alone(statement));
            const auto result = apply_to(database, directory);
            expect_ways_out(result, "0001_initial");
            expect_failed(result, {"0001_initial/up.sql", "section 1", "cannot control the transaction",
                                   "may be partly changed"});
            expect_without(result.errors, "adopt <migration>");
            expect(eq(history(database), std::string{"1|0001_initial|f\n"}));
        }
    };

    "a COPY with the client is refused"_test = [&] {
        for (const std::string_view copy : {"COPY a FROM STDIN;", "COPY a TO STDOUT;"}) {
            const test_database database{*server};
            migrations_directory directory;
            directory.add("initial", create_table);
            directory.add("copy", alone(copy));
            const auto result = apply_to(database, directory);
            expect_ways_out(result, "0002_copy");
            expect_failed(result, {"0002_copy/up.sql", "section 1", "COPY"});
            expect(eq(database.run("SELECT count(*) FROM a"), std::string{"3\n"}));
        }
    };

    "a connection lost in the statement leaves it unfinished"_test = [&] {
        const test_database database{*server};
        migrations_directory directory;
        directory.add("initial", alone("SELECT pg_terminate_backend(pg_backend_pid());"));
        const auto result = apply_to(database, directory);
        expect_ways_out(result, "0001_initial");
        expect_failed(result, {"0001_initial/up.sql", "section 1", "57P01"});
        expect(eq(history(database), std::string{"1|0001_initial|f\n"}));
    };

    "a statement that finished and could not be recorded is unfinished"_test = [&] {
        const test_database database{*server};
        migrations_directory directory;
        directory.add("initial", create_table);
        expect_status(apply_to(database, directory), 0);
        before_record(database, "UPDATE", "IF NOT NEW.adopted THEN RAISE EXCEPTION 'not today'; END IF");
        directory.add("index", alone(create_index));
        const auto result = apply_to(database, directory);
        expect_ways_out(result, "0002_index");
        expect_failed(result, {"0002_index/up.sql", "the statement finished", "history", "not today"});
        expect_without(result.output, "Applied");
        expect(eq(indexes(database), std::string{"t\n"}));
        expect(eq(history(database), std::string{"1|0001_initial|t\n2|0002_index|f\n"}));
        expect_status(run_on(database, directory, {"adopt", "0002_index"}), 0);
    };

    "when the connection is lost while the time is written, the result is not known"_test = [&] {
        const test_database database{*server};
        migrations_directory directory;
        directory.add("initial", create_table);
        expect_status(apply_to(database, directory), 0);
        on_commit(database, "UPDATE", leave);
        directory.add("index", alone(create_index));
        const auto result = apply_to(database, directory);
        expect_failed(result, {"0002_index/up.sql", "the statement finished", "committing", "not known", "status"});
        expect_without(result.errors, "is unfinished"); // it may not be
    };

    "a row that disappears while the statement runs is noticed"_test = [&] {
        const test_database database{*server};
        migrations_directory directory;
        directory.add("initial", alone("DELETE FROM public.atlas_migrations;"));
        const auto result = apply_to(database, directory);
        expect_failed(result, {"0001_initial/up.sql", "the statement finished", "history"});
        expect_without(result.output, "Applied");
    };
};

ut::suite<"migrate/apply: --retry"> migrate_retry_suite = [] {
    using namespace ut;
    using namespace no_transaction_fixture;

    const auto server = atlas_test::conninfo();
    if (!server) {
        return;
    }

    "a corrected file runs again, and then the ones after it"_test = [&] {
        const test_database database{*server};
        migrations_directory directory;
        directory.add("initial", create_table);
        directory.add("index", alone(create_unique_index));
        directory.add("more", "CREATE TABLE later (id int);\n");
        directory.add("last", alone("VACUUM a;"));
        expect_ways_out(apply_to(database, directory), "0002_index");
        const auto old_checksum = checksum(database, 2);

        // The index is still there, so it fails again.
        const auto again = retry(database, directory, "0002_index");
        expect_ways_out(again, "0002_index");
        expect_failed(again, {"0002_index/up.sql", "42P07"});
        expect_without(again.output, "Applied");
        expect(eq(history(database), std::string{"1|0001_initial|t\n2|0002_index|f\n"}));
        expect(!has_relation(database, "later"));

        database.run("DROP INDEX a_id");
        directory.write("0002_index/up.sql", alone(create_index));
        const auto result = retry(database, directory, "0002_index");
        expect_status(result, 0);
        expect_contains(result.output, "\nApplied 0002_index\nApplied 0003_more\nApplied 0004_last\n");
        expect_without(result.output, "0001_initial");
        expect_without(result.output, "waiting");
        expect(eq(indexes(database), std::string{"t\n"}));
        expect(eq(history(database), std::string{"1|0001_initial|t\n2|0002_index|t\n3|0003_more|t\n4|0004_last|t\n"}));
        expect(eq(database.run("SELECT DISTINCT adopted FROM public.atlas_migrations"), std::string{"f\n"}));
        expect(neq(checksum(database, 2), old_checksum));
        expect_status(run_on(database, directory, {"status"}), 0);
    };

    "outside a transaction, the new checksum is recorded before the statement runs"_test = [&] {
        const test_database database{*server};
        migrations_directory directory;
        directory.add("initial", alone("SELECT 1/0;"));
        expect_ways_out(apply_to(database, directory), "0001_initial");
        const auto first = checksum(database, 1);

        // Two statements do not get that far.
        directory.write("0001_initial/up.sql", alone("SELECT 1; SELECT 2;"));
        const auto unparsed = retry(database, directory, "0001_initial");
        expect_ways_out(unparsed, "0001_initial");
        expect_failed(unparsed, {"0001_initial/up.sql", "42601"});
        expect(eq(checksum(database, 1), first));

        directory.write("0001_initial/up.sql", alone("SELECT 2/0;"));
        expect_ways_out(retry(database, directory, "0001_initial"), "0001_initial");
        const auto second = checksum(database, 1);
        expect(neq(second, first));
        expect(eq(history(database), std::string{"1|0001_initial|f\n"}));

        directory.write("0001_initial/up.sql", alone("SELECT 2;"));
        expect_status(retry(database, directory, "0001_initial"), 0);
        expect(neq(checksum(database, 1), second));
        expect(eq(history(database), std::string{"1|0001_initial|t\n"}));
    };

    "a file that runs in a transaction can be tried again, and a failure leaves it as it was"_test = [&] {
        const test_database database{*server};
        migrations_directory directory;
        directory.add("initial", "CREATE TABLE b (id int UNIQUE DEFERRABLE INITIALLY DEFERRED);\n");
        directory.add("commit", "SELECT 1; COMMIT;\n");
        directory.add("more", "CREATE TABLE later (id int);\n");
        expect_ways_out(apply_to(database, directory), "0002_commit");
        const auto rows = database.run("TABLE public.atlas_migrations ORDER BY number");
        const auto expect_same = [&](const std::string &up_sql, const std::vector<std::string_view> &parts) {
            directory.write("0002_commit/up.sql", up_sql);
            const auto result = retry(database, directory, "0002_commit");
            expect_ways_out(result, "0002_commit");
            expect_failed(result, parts);
            expect_without(result.output, "Applied");
            expect(eq(database.run("TABLE public.atlas_migrations ORDER BY number"), rows));
            expect(!has_relation(database, "c"));
            expect(!has_relation(database, "later"));
        };
        expect_same("CREATE TABLE c (id int);\n-- atlas: next\nSELECT 1/0;\n",
                    {"0002_commit/up.sql", "section 2", "line 3", "22012"});
        expect_same("CREATE TABLE c (id int); INSERT INTO b VALUES (1), (1);\n", {"committing", "23505"});
        expect_same("SELECT 1; ROLLBACK;\n", {"0002_commit/up.sql", "section 1", "may be partly changed"});

        directory.write("0002_commit/up.sql", "CREATE TABLE c (id int);\n");
        const auto result = retry(database, directory, "0002_commit");
        expect_status(result, 0);
        expect_contains(result.output, "\nApplied 0002_commit\nApplied 0003_more\n");
        expect(has_relation(database, "c"));
        expect(eq(history(database), std::string{"1|0001_initial|t\n2|0002_commit|t\n3|0003_more|t\n"}));
        expect_status(run_on(database, directory, {"status"}), 0); // the checksum is the new one
    };

    "a retry that cannot write in the history leaves the migration unfinished"_test = [&] {
        for (const bool in_transaction : {false, true}) {
            const test_database database{*server};
            migrations_directory directory;
            directory.add("initial", alone("SELECT 1/0;"));
            expect_ways_out(apply_to(database, directory), "0001_initial");
            before_record(database, "UPDATE", "RAISE EXCEPTION 'not today'");
            directory.write("0001_initial/up.sql",
                            in_transaction ? "CREATE TABLE b (id int);\n" : alone("CREATE TABLE b (id int);"));
            const auto result = retry(database, directory, "0001_initial");
            expect_ways_out(result, "0001_initial");
            expect_failed(result, {"history", "not today"});
            expect(!has_relation(database, "b"));
            expect(eq(history(database), std::string{"1|0001_initial|f\n"}));
        }
    };

    "when the connection is lost during the commit of a retry, the result is not known"_test = [&] {
        const test_database database{*server};
        migrations_directory directory;
        directory.add("initial", alone("SELECT 1/0;"));
        expect_ways_out(apply_to(database, directory), "0001_initial");
        on_commit(database, "UPDATE", leave);
        directory.write("0001_initial/up.sql", "SELECT 1;\n");
        const auto result = retry(database, directory, "0001_initial");
        expect_failed(result, {"0001_initial", "committing", "not known", "status"});
        expect_without(result.errors, "is unfinished");
    };

    "a migration that is not unfinished is an error, and nothing runs"_test = [&] {
        const test_database database{*server};
        migrations_directory directory;
        directory.add("initial", create_table);
        directory.add("index", alone(create_index));
        const auto expect_refused = [&](const std::string &migration, std::string_view state) {
            const auto result = retry(database, directory, migration);
            expect_failed(result, {migration, state, "Nothing was run"});
            expect_without(result.output, "Applied");
        };
        expect_refused("0001_initial", "is pending");
        expect(!has_relation(database, "public.atlas_migrations"));
        expect(!has_relation(database, "a"));

        expect_status(apply_to(database, directory), 0);
        directory.add("more", "CREATE TABLE later (id int);\n");
        const auto rows = database.run("TABLE public.atlas_migrations");
        expect_refused("0001_initial", "already applied");
        expect_refused("0002_index", "already applied");
        expect_refused("0003_more", "is pending");
        expect(eq(database.run("TABLE public.atlas_migrations"), rows));
        expect(!has_relation(database, "later"));

        leave_unfinished(database);
        const auto other = retry(database, directory, "0001_initial");
        expect_failed(other, {"0001_initial is already applied", "\"0002_index\" is unfinished", "--retry 0002_index"});
        expect_refused("0003_more", "is pending");
        expect(!has_relation(database, "later"));
    };

    "after a retry, another unfinished migration still stops apply"_test = [&] {
        const test_database database{*server};
        migrations_directory directory;
        directory.add("one", "SELECT 1;\n");
        directory.add("two", "SELECT 2;\n");
        expect_status(apply_to(database, directory), 0);
        database.run("UPDATE public.atlas_migrations SET applied_at = NULL"); // only a person can do this
        const auto result = retry(database, directory, "0001_one");
        expect_contains(result.output, "Applied 0001_one\n");
        expect_ways_out(result, "0002_two");
        expect(eq(history(database), std::string{"1|0001_one|t\n2|0002_two|f\n"}));
    };

    "a history that does not match the files is refused"_test = [&] {
        const test_database database{*server};
        migrations_directory directory;
        directory.add("initial", "SELECT 1;\n");
        directory.add("fail", alone("SELECT 1/0;"));
        expect_ways_out(apply_to(database, directory), "0002_fail");
        directory.write("0001_initial/up.sql", "SELECT 2;\n");
        directory.write("0002_fail/up.sql", alone("CREATE TABLE later (id int);"));
        expect_failed(retry(database, directory, "0002_fail"), {"0001_initial/up.sql", "has changed"});
        expect(!has_relation(database, "later"));
    };
};

ut::suite<"migrate/apply: two runners outside a transaction"> migrate_no_transaction_runners_suite = [] {
    using namespace ut;
    using namespace no_transaction_fixture;

    const auto server = atlas_test::conninfo();
    if (!server) {
        return;
    }

    const auto start = [](const test_database &database, const migrations_directory &directory, words options = {}) {
        return std::async(std::launch::async, [&database, &directory, options = std::move(options)] {
            return apply_to(database, directory, options);
        });
    };
    // The build of an index waits for the transactions that write in its table.
    const auto is_building = [](const test_database &database) {
        return database.run("SELECT count(*) FROM pg_stat_activity WHERE datname = current_database() AND"
                            " wait_event_type = 'Lock' AND query LIKE '%CREATE INDEX CONCURRENTLY%'"
                            " AND pid <> pg_backend_pid()") == "1\n";
    };
    // A runner that waits has no transaction open between two tries.
    const auto is_waiting = [](const test_database &database) {
        return database.run("SELECT count(*) FROM pg_stat_activity WHERE datname = current_database()"
                            " AND query LIKE '%pg_try_advisory_lock%' AND state = 'idle' AND xact_start IS NULL"
                            " AND pid <> pg_backend_pid()") == "1\n";
    };

    "one builds the index while the other waits, and status says that it may be running"_test = [&] {
        const test_database database{*server};
        migrations_directory directory;
        directory.add("initial", create_table);
        expect_status(apply_to(database, directory), 0);
        directory.add("index", alone(create_index));
        directory.add("more", "INSERT INTO a VALUES (3);\n");

        // Declared first, so that when the test stops early the transaction ends before it
        // waits for the runners.
        std::future<command_result> one;
        std::future<command_result> other;
        auto writer = database.connect();
        writer.run("BEGIN; INSERT INTO a VALUES (4)");
        one = start(database, directory);
        expect(becomes_true([&] { return is_building(database); }));
        for (const std::string command : {"plan", "status"}) {
            const auto result = run_on(database, directory, {command});
            expect_failed(result, {"\"0002_index\" is unfinished", "may still be running"});
        }
        other = start(database, directory);
        expect(becomes_true([&] { return is_waiting(database); }));
        std::this_thread::sleep_for(std::chrono::milliseconds{1200});
        expect(is_waiting(database));
        expect(is_building(database));
        writer.run("COMMIT");

        const auto first = one.get();
        const auto second = other.get();
        expect_status(first, 0);
        expect_status(second, 0);
        const auto output = first.output + second.output;
        expect(eq(occurrences(output, "Applied 0002_index"), 1_ul)) << output;
        expect(eq(occurrences(output, "Applied 0003_more"), 1_ul)) << output;
        expect(eq(occurrences(second.output, "waiting"), 1_ul)) << second.output;
        expect(eq(indexes(database), std::string{"t\n"}));
        expect(eq(database.run("SELECT count(*) FROM a"), std::string{"5\n"}));
        expect(eq(history(database), std::string{"1|0001_initial|t\n2|0002_index|t\n3|0003_more|t\n"}));
    };

    "two runners started together build an index once"_test = [&] {
        const test_database database{*server};
        migrations_directory directory;
        directory.add("initial", "CREATE TABLE a AS SELECT generate_series(1, 200000) AS id;\n");
        directory.add("index", alone(create_index));
        directory.add("other_index", alone("CREATE INDEX CONCURRENTLY ON a ((id + 1));"));
        auto one = start(database, directory);
        auto other = start(database, directory);
        const auto first = one.get();
        const auto second = other.get();
        expect_status(first, 0);
        expect_status(second, 0);
        expect(eq(occurrences(first.output + second.output, "Applied "), 3_ul)) << first.output << second.output;
        expect(eq(indexes(database), std::string{"t\nt\n"}));
        expect(eq(history(database), std::string{"1|0001_initial|t\n2|0002_index|t\n3|0003_other_index|t\n"}));
    };

    "a retry waits for a runner that is still running the migration, and then runs nothing"_test = [&] {
        const test_database database{*server};
        migrations_directory directory;
        directory.add("initial", create_table);
        expect_status(apply_to(database, directory), 0);
        directory.add("index", alone(create_index));
        std::future<command_result> one;
        std::future<command_result> other;
        auto writer = database.connect();
        writer.run("BEGIN; INSERT INTO a VALUES (4)");
        one = start(database, directory);
        expect(becomes_true([&] { return is_building(database); }));
        other = start(database, directory, {"--retry", "0002_index"});
        expect(becomes_true([&] { return is_waiting(database); }));
        writer.run("COMMIT");
        expect_status(one.get(), 0);
        const auto refused = other.get();
        expect_failed(refused, {"0002_index is already applied", "Nothing was run"});
        expect_contains(refused.output, "waiting");
        expect(eq(indexes(database), std::string{"t\n"}));
    };
};
