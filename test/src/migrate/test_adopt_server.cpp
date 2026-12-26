// The `adopt` command on a server (SPEC-0011, rules 4, 10 to 14 and 23 to 25). Each test
// has a database of its own.
#include <boost/ut.hpp>

#include "../../async/async_test_support.hpp"
#include "atlas/migrate/describe.hpp"
#include "atlas/schema/ddl.hpp"
#include "atlas/schema/mapping.hpp"
#include "atlas/schema/storage.hpp"
#include "migrations_directory.hpp"
#include "server_test_support.hpp"
#include "test_database.hpp"

#include <cstdint>
#include <format>
#include <future>
#include <string>
#include <string_view>
#include <vector>

namespace ut = boost::ut;

namespace adopt_fixture {

using namespace migrate_test;

struct Note {
    std::int64_t id{};
    std::string text{};
};

inline constexpr auto schema = atlas::make_storage(
    atlas::make_table<Note>("notes", atlas::make_column("id", &Note::id, atlas::primary_key(), atlas::generated()),
                            atlas::make_column("text", &Note::text)));

[[nodiscard]] auto adopt(const test_database &database, const migrations_directory &directory,
                         const std::string &migration) -> command_result {
    return run_on(database, directory, {"adopt", migration});
}

// Every row, with whether it was adopted and whether its time is about now.
[[nodiscard]] auto adoptions(const test_database &database) -> std::string {
    return database.run("SELECT name, adopted, now() - applied_at BETWEEN '0' AND '1 minute'"
                        " FROM public.atlas_migrations ORDER BY number");
}

// Migrations that would fail if they ran.
void add_failing(migrations_directory &directory, int count) {
    for (int step = 1; step <= count; ++step) {
        directory.add("step", std::format("SELECT {}/0;\n", step));
    }
}

} // namespace adopt_fixture

ut::suite<"migrate/adopt: server"> migrate_adopt_server_suite = [] {
    using namespace ut;
    using namespace adopt_fixture;

    const auto server = atlas_test::conninfo();
    if (!server) {
        return;
    }

    "a database created by create_schema_sql() is adopted, and apply runs only what comes after"_test = [&] {
        const test_database database{*server};
        for (const auto &statement : atlas::create_schema_sql(schema)) {
            database.run(statement);
        }
        database.run("INSERT INTO notes (text) VALUES ('kept')");
        const migrations_directory directory;
        expect_status(directory.run({"make", "initial"}, atlas::migrate::describe(schema)), 0);

        const auto adopted = adopt(database, directory, "0001_initial");
        expect_status(adopted, 0);
        expect(adopted.output.starts_with(std::format("Database \"{}\", role ", database.name()))) << adopted.output;
        expect_contains(adopted.output, "\nAdopted 0001_initial\n");
        expect_contains(adopted.output, "did not compare the tables");
        expect(eq(adoptions(database), std::string{"0001_initial|t|t\n"}));
        expect(eq(database.run("SELECT text FROM notes"), std::string{"kept\n"}));
        expect_status(run_on(database, directory, {"status"}), 0);

        expect_status(directory.run({"make", "fill", "--empty"}, atlas::migrate::describe(schema)), 0);
        directory.write("0002_fill/up.sql", "INSERT INTO notes (text) VALUES ('new');\n");
        const auto applied = apply_to(database, directory);
        expect_status(applied, 0);
        expect_contains(applied.output, "Applied 0002_fill\n");
        expect_without(applied.output, "0001_initial");
        expect_without(applied.output, "waiting"); // for the lock of adopt
        expect(eq(adoptions(database), std::string{"0001_initial|t|t\n0002_fill|f|t\n"}));
        expect(eq(database.run("SELECT text FROM notes ORDER BY id"), std::string{"kept\nnew\n"}));
    };

    "every pending migration before the named one is adopted too"_test = [&] {
        const test_database database{*server};
        migrations_directory directory;
        directory.add("first", "SELECT 1;\n");
        expect_status(apply_to(database, directory), 0);
        const auto first_row = database.run("TABLE public.atlas_migrations");
        add_failing(directory, 3);
        const auto result = adopt(database, directory, "0003_step");
        expect_status(result, 0);
        expect_contains(result.output, "\nAdopted 0002_step\nAdopted 0003_step\n");
        expect_without(result.output, "0001_first");
        expect_without(result.output, "0004_step");
        expect(eq(adoptions(database), std::string{"0001_first|f|t\n0002_step|t|t\n0003_step|t|t\n"}));
        expect(eq(database.run("SELECT * FROM public.atlas_migrations WHERE number = 1"), first_row));
        // The checksums are those that apply compares.
        directory.write("0004_step/up.sql", "SELECT 4;\n");
        expect_status(apply_to(database, directory), 0);
    };

    "all of them are recorded, or none"_test = [&] {
        const test_database database{*server};
        migrations_directory directory;
        directory.add("first", "SELECT 1;\n");
        expect_status(apply_to(database, directory), 0);
        add_failing(directory, 2);
        database.run("ALTER TABLE public.atlas_migrations ADD CHECK (number < 3)");
        const auto result = adopt(database, directory, "0003_step");
        expect_status(result, 1);
        expect_contains(result.errors, "0003_step");
        expect_contains(result.errors, "23514");
        expect_without(result.output, "Adopted");
        expect(eq(history(database), std::string{"1|0001_first|t\n"}));
    };

    "a commit that fails records nothing"_test = [&] {
        const test_database database{*server};
        migrations_directory directory;
        directory.add("first", "SELECT 1;\n");
        expect_status(apply_to(database, directory), 0);
        add_failing(directory, 1);
        const auto on_commit = [&](std::string_view statement) {
            database.run(std::format("CREATE OR REPLACE FUNCTION public.on_commit() RETURNS trigger LANGUAGE plpgsql"
                                     " AS $$ BEGIN {}; RETURN NULL; END $$",
                                     statement));
        };
        on_commit("RAISE EXCEPTION 'not today'");
        database.run("CREATE CONSTRAINT TRIGGER on_commit AFTER INSERT ON public.atlas_migrations"
                     " DEFERRABLE INITIALLY DEFERRED FOR EACH ROW EXECUTE FUNCTION public.on_commit()");
        const auto refused = adopt(database, directory, "0002_step");
        expect_status(refused, 1);
        expect_contains(refused.errors, "not today");
        expect_without(refused.errors, "not known");
        expect_without(refused.output, "Adopted");
        expect(eq(history(database), std::string{"1|0001_first|t\n"}));

        on_commit("PERFORM pg_terminate_backend(pg_backend_pid())");
        const auto lost = adopt(database, directory, "0002_step");
        expect_status(lost, 1);
        expect_contains(lost.errors, "not known");
        expect_contains(lost.errors, "status");
    };
};

ut::suite<"migrate/adopt: rule 24"> migrate_adopt_states_suite = [] {
    using namespace ut;
    using namespace adopt_fixture;

    const auto server = atlas_test::conninfo();
    if (!server) {
        return;
    }

    "a migration that is applied changes nothing, also if a later one is unfinished"_test = [&] {
        const test_database database{*server};
        migrations_directory directory;
        directory.add("one", "SELECT 1;\n");
        directory.add("two", "SELECT 2;\n");
        expect_status(apply_to(database, directory), 0);
        for (const bool later_is_unfinished : {false, true}) {
            if (later_is_unfinished) {
                leave_unfinished(database);
            }
            const auto rows = database.run("SELECT xmin, * FROM public.atlas_migrations ORDER BY number");
            const auto result = adopt(database, directory, "0001_one");
            expect_status(result, 0);
            expect_contains(result.output, "0001_one is already applied");
            expect(eq(database.run("SELECT xmin, * FROM public.atlas_migrations ORDER BY number"), rows));
        }
    };

    "an unfinished migration is finished, with the checksum of the file as it is now"_test = [&] {
        const test_database database{*server};
        migrations_directory directory;
        directory.add("one", "SELECT 1;\n");
        directory.add("two", "SELECT 2;\n");
        expect_status(apply_to(database, directory), 0);
        leave_unfinished(database);
        directory.write("0002_two/up.sql", "SELECT 'corrected';\n");
        directory.add("three", "SELECT 3;\n");
        const auto result = adopt(database, directory, "0002_two");
        expect_status(result, 0);
        expect_contains(result.output, "\nAdopted 0002_two\n");
        expect_contains(result.output, "did not compare the tables");
        expect(eq(adoptions(database), std::string{"0001_one|f|t\n0002_two|t|t\n"}));
        const auto next = apply_to(database, directory);
        expect_status(next, 0);
        expect_contains(next.output, "Applied 0003_three\n");
    };

    "nothing is adopted after an unfinished migration"_test = [&] {
        const test_database database{*server};
        migrations_directory directory;
        directory.add("one", "SELECT 1;\n");
        expect_status(apply_to(database, directory), 0);
        leave_unfinished(database);
        directory.add("two", "SELECT 2;\n");
        const auto rows = database.run("TABLE public.atlas_migrations");
        const auto result = adopt(database, directory, "0002_two");
        expect_status(result, 1);
        expect_contains(result.errors, "0001_one");
        expect_contains(result.errors, "unfinished");
        expect_contains(result.errors, "adopt 0001_one");
        expect_contains(result.errors, "apply --retry 0001_one");
        expect_without(result.output, "Adopted");
        expect(eq(database.run("TABLE public.atlas_migrations"), rows));
    };
};

ut::suite<"migrate/adopt: history"> migrate_adopt_history_suite = [] {
    using namespace ut;
    using namespace adopt_fixture;

    const auto server = atlas_test::conninfo();
    if (!server) {
        return;
    }

    "a history that does not match the files is refused"_test = [&] {
        const test_database database{*server};
        migrations_directory directory;
        directory.add("one", "SELECT 1;\n");
        expect_status(apply_to(database, directory), 0);
        directory.write("0001_one/up.sql", "SELECT 2;\n");
        directory.add("two", "SELECT 2;\n");
        for (const std::string name : {"0001_one", "0002_two"}) {
            const auto result = adopt(database, directory, name);
            expect_status(result, 1);
            expect_contains(result.errors, "0001_one/up.sql");
        }
        expect(eq(history(database), std::string{"1|0001_one|t\n"}));
    };

    "a migration that only the database has is named, and cannot be adopted"_test = [&] {
        const test_database database{*server};
        {
            migrations_directory newer;
            newer.add("one", "SELECT 1;\n");
            newer.add("two", "SELECT 2;\n");
            expect_status(apply_to(database, newer), 0);
        }
        migrations_directory directory;
        directory.add("one", "SELECT 1;\n");
        const auto applied = adopt(database, directory, "0001_one");
        expect_status(applied, 0);
        expect_contains(applied.output, "not in the directory");
        expect_contains(applied.output, "0002_two");
        expect_status(adopt(database, directory, "0002_two"), 1);
    };

    "the role needs what apply needs"_test = [&] {
        test_database database{*server};
        const auto runner = database.create_role("runner");
        migrations_directory directory;
        directory.add("one", "SELECT 1;\n");
        const auto conninfo = database.conninfo({"role=" + runner});
        const auto expect_missing = [&](std::string_view privilege) {
            const auto result = run_on(conninfo, directory, {"adopt", "0001_one"});
            expect_status(result, 1);
            expect_contains(result.errors, privilege);
            expect_contains(result.errors, runner);
        };
        expect_missing("CREATE");
        expect(!has_relation(database, "public.atlas_migrations"));

        expect_status(adopt(database, directory, "0001_one"), 0);
        database.run("DELETE FROM public.atlas_migrations");
        for (const std::string_view missing : {"SELECT", "INSERT", "UPDATE"}) {
            database.run(std::format("GRANT SELECT, INSERT, UPDATE ON public.atlas_migrations TO {0};"
                                     "REVOKE {1} ON public.atlas_migrations FROM {0}",
                                     runner, missing));
            expect_missing(missing);
            expect(eq(history(database), std::string{}));
        }
        database.run("GRANT SELECT, INSERT, UPDATE ON public.atlas_migrations TO " + runner);
        expect_status(run_on(conninfo, directory, {"adopt", "0001_one"}), 0);
    };

    "a table that belongs to another role is refused"_test = [&] {
        test_database database{*server};
        const auto planter = database.create_role("planter");
        migrations_directory directory;
        directory.add("one", "SELECT 1;\n");
        expect_status(adopt(database, directory, "0001_one"), 0);
        database.run("DELETE FROM public.atlas_migrations; GRANT CREATE ON SCHEMA public TO " + planter +
                     "; ALTER TABLE public.atlas_migrations OWNER TO " + planter);
        const auto result = adopt(database, directory, "0001_one");
        expect_status(result, 1);
        expect_contains(result.errors, planter);
        expect(eq(history(database), std::string{}));
    };

    "the defaults of the role for transactions do not matter"_test = [&] {
        const test_database database{*server};
        migrations_directory directory;
        directory.add("one", "SELECT 1;\n");
        const auto conninfo =
            database.conninfo({"default_transaction_isolation=serializable", "default_transaction_read_only=on"});
        expect_status(run_on(conninfo, directory, {"adopt", "0001_one"}), 0);
        expect(eq(adoptions(database), std::string{"0001_one|t|t\n"}));
    };

    "it waits for the lock, and then reads the history"_test = [&] {
        const test_database database{*server};
        migrations_directory directory;
        directory.add("one", "SELECT 1;\n");
        directory.add("two", "SELECT 2;\n");
        std::future<command_result> waiting;
        auto holder = database.connect();
        holder.run(std::string{take_lock});
        waiting = std::async(std::launch::async, [&] { return adopt(database, directory, "0002_two"); });
        expect(becomes_true([&] {
            return holder.run("SELECT count(*) FROM pg_stat_activity WHERE datname = current_database()"
                              " AND query LIKE '%pg_try_advisory_lock%' AND pid <> pg_backend_pid()") == "1\n";
        }));
        expect(!has_relation(database, "public.atlas_migrations"));
        // The one with the lock finishes the first migration meanwhile.
        holder.run("CREATE TABLE public.atlas_migrations (number bigint PRIMARY KEY, name text NOT NULL, checksum text"
                   " NOT NULL, adopted boolean NOT NULL, applied_at timestamptz);"
                   "INSERT INTO public.atlas_migrations VALUES (1, '0001_one', encode(sha256(E'SELECT 1;\\n'), 'hex'),"
                   " false, now())");
        holder.run(std::string{give_lock});
        const auto result = waiting.get();
        expect_status(result, 0);
        expect(eq(occurrences(result.output, "waiting"), 1_ul)) << result.output;
        expect_without(result.output, "Adopted 0001_one");
        expect(eq(adoptions(database), std::string{"0001_one|f|t\n0002_two|t|t\n"}));
    };
};
