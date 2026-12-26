// The `plan` and `status` commands on a server (SPEC-0011, rules 6 to 12). Each test has
// a database of its own.
#include <boost/ut.hpp>

#include "../../async/async_test_support.hpp"
#include "migrations_directory.hpp"
#include "server_test_support.hpp"
#include "test_database.hpp"

#include <format>
#include <string>
#include <string_view>
#include <vector>

namespace ut = boost::ut;

namespace plan_status_fixture {

using namespace migrate_test;

const std::vector<std::string> readers{"plan", "status"};

// The exit statuses of plan, status and apply, in the order of the table in rule 9.
void expect_statuses(const test_database &database, const migrations_directory &directory, int plan, int status,
                     int apply) {
    expect_status(run_on(database, directory, {"plan"}), plan);
    expect_status(run_on(database, directory, {"status"}), status);
    expect_status(apply_to(database, directory), apply);
}

} // namespace plan_status_fixture

ut::suite<"migrate/plan and status: exit status"> migrate_plan_status_states_suite = [] {
    using namespace ut;
    using namespace plan_status_fixture;

    const auto server = atlas_test::conninfo();
    if (!server) {
        return;
    }

    "each state gives the exit status of rule 9"_test = [&] {
        const test_database database{*server};
        migrations_directory directory;
        directory.add("one", "CREATE TABLE a (id int);\n");
        directory.add("two", "CREATE TABLE b (id int);\n");
        expect_statuses(database, directory, 0, 1, 0); // some are pending
        expect_statuses(database, directory, 0, 0, 0); // nothing is pending
        leave_unfinished(database);
        expect_statuses(database, directory, 1, 1, 1);
        // Also with a pending one after it, which apply does not run.
        directory.add("three", "CREATE TABLE c (id int);\n");
        expect_statuses(database, directory, 1, 1, 1);
        expect(!has_relation(database, "c"));
        // The history does not match the files.
        database.run("UPDATE public.atlas_migrations SET applied_at = now(), checksum = ''");
        expect_statuses(database, directory, 1, 1, 1);
        expect(!has_relation(database, "c"));
    };

    "a pending migration that fails gives apply the status 1"_test = [&] {
        const test_database database{*server};
        migrations_directory directory;
        directory.add("one", "SELECT 1/0;\n");
        expect_statuses(database, directory, 0, 1, 1);
    };

    "a history that does not match names the first migration that differs"_test = [&] {
        const test_database database{*server};
        migrations_directory directory;
        for (const std::string_view name : {"one", "two", "three"}) {
            directory.add(name, "SELECT 1;\n");
        }
        expect_status(apply_to(database, directory), 0);
        directory.write("0002_two/up.sql", "SELECT 2;\n");
        directory.write("0003_three/up.sql", "SELECT 3;\n");
        for (const auto &command : readers) {
            const auto result = run_on(database, directory, {command});
            expect_status(result, 1);
            expect_contains(result.errors, "0002_two");
            expect_contains(result.errors, "has changed");
            expect_without(result.errors + result.output, "0003_three");
        }
    };

    "a database ahead of the files is not an error"_test = [&] {
        const test_database database{*server};
        {
            migrations_directory newer;
            newer.add("one", "SELECT 1;\n");
            newer.add("two", "SELECT 2;\n");
            expect_status(apply_to(database, newer), 0);
        }
        migrations_directory directory;
        directory.add("one", "SELECT 1;\n");
        for (const auto &command : readers) {
            const auto result = run_on(database, directory, {command});
            expect_status(result, 0);
            expect_contains(result.output, "0002_two");
            expect_contains(result.output, "not in the directory");
            expect_contains(result.output, "Nothing is pending.");
        }
        leave_unfinished(database);
        for (const auto &command : readers) {
            const auto result = run_on(database, directory, {command});
            expect_status(result, 1);
            expect_contains(result.errors, "0002_two");
            expect_contains(result.errors, "not in the directory");
            expect_without(result.errors, "adopt");
            expect_without(result.errors, "--retry");
        }
    };
};

ut::suite<"migrate/plan and status: output"> migrate_plan_status_output_suite = [] {
    using namespace ut;
    using namespace plan_status_fixture;

    const auto server = atlas_test::conninfo();
    if (!server) {
        return;
    }

    "plan lists the pending migrations with their instructions and warnings"_test = [&] {
        const test_database database{*server};
        migrations_directory directory;
        directory.add("one", "-- warning: this one ran\nSELECT 1;\n");
        expect_status(apply_to(database, directory), 0);
        directory.add("two", "SELECT 1;\n");
        directory.add("three", "-- atlas: destructive\n-- why\n-- warning: first\nSELECT 1;\n"
                               "-- atlas: next\n-- warning: second\nSELECT 2;\n");
        directory.add("four", "-- atlas: no-transaction\nVACUUM;\n");
        const auto result = run_on(database, directory, {"plan"});
        expect_status(result, 0);
        expect(eq(result.output, std::string{"Pending migrations, in order:\n"
                                             "  0002_two\n"
                                             "  0003_three\n"
                                             "    -- atlas: destructive\n"
                                             "    -- warning: first\n"
                                             "    -- warning: second\n"
                                             "  0004_four\n"
                                             "    -- atlas: no-transaction\n"}));
        expect(eq(history(database), std::string{"1|0001_one|t\n"}));
    };

    "status lists every migration with its state and time"_test = [&] {
        const test_database database{*server};
        migrations_directory directory;
        for (const std::string_view name : {"one", "two", "three"}) {
            directory.add(name, "SELECT 1;\n");
        }
        expect_status(apply_to(database, directory), 0);
        directory.add("four", "SELECT 1;\n");
        directory.add("five", "SELECT 1;\n");
        database.run("UPDATE public.atlas_migrations SET adopted = true, applied_at = '2026-01-02 03:04:05.6+00'"
                     " WHERE number = 1;"
                     "UPDATE public.atlas_migrations SET applied_at = '2026-01-02 03:04:05+02' WHERE number = 2;"
                     "UPDATE public.atlas_migrations SET applied_at = '2026-11-12 13:14:15+00' WHERE number = 3");
        // The time does not depend on the settings of the session.
        const auto conninfo = database.conninfo({"TimeZone=Asia/Tokyo", "DateStyle=German"});
        const auto pending = run_on(conninfo, directory, {"status"});
        expect_status(pending, 1);
        const std::string first = "adopted     0001_one  2026-01-02 03:04:05 UTC\n"
                                  "applied     0002_two  2026-01-02 01:04:05 UTC\n";
        const std::string last = "pending     0004_four\n"
                                 "pending     0005_five\n";
        expect(eq(pending.output, first + "applied     0003_three  2026-11-12 13:14:15 UTC\n" + last));
        expect_contains(pending.errors, "2 migrations are pending");

        // An unfinished one is not adopted, whatever the row says.
        database.run("UPDATE public.atlas_migrations SET adopted = true, applied_at = NULL WHERE number = 3");
        const auto unfinished = run_on(conninfo, directory, {"status"});
        expect_status(unfinished, 1);
        expect(eq(unfinished.output, first + "unfinished  0003_three\n" + last));
        expect_contains(unfinished.errors, "0003_three");
        expect_contains(unfinished.errors, "adopt 0003_three");
        expect_contains(unfinished.errors, "apply --retry 0003_three");
    };

    "status shows the state of a migration that is not in the directory"_test = [&] {
        const test_database database{*server};
        migrations_directory directory;
        directory.add("one", "SELECT 1;\n");
        expect_status(apply_to(database, directory), 0);
        database.run("INSERT INTO public.atlas_migrations VALUES"
                     " (2, E'0002_\\x1b[2J', '', false, '2026-01-02 03:04:05+00')");
        const auto result = run_on(database, directory, {"status"});
        expect_status(result, 0);
        expect_contains(result.output,
                        "applied     \"0002_\\x1B[2J\"  2026-01-02 03:04:05 UTC (not in the directory)\n");
    };
};

ut::suite<"migrate/plan and status: a role that only reads"> migrate_plan_status_reader_suite = [] {
    using namespace ut;
    using namespace plan_status_fixture;

    const auto server = atlas_test::conninfo();
    if (!server) {
        return;
    }

    "without a history everything is pending, and no table is created"_test = [&] {
        test_database database{*server};
        const auto reader = database.create_role("reader");
        migrations_directory directory;
        directory.add("one", "CREATE TABLE a (id int);\n");
        // The second role could create the table.
        for (const auto &conninfo : {database.conninfo({"role=" + reader}), database.conninfo()}) {
            const auto plan = run_on(conninfo, directory, {"plan"});
            expect_status(plan, 0);
            expect_contains(plan.output, "0001_one");
            const auto status = run_on(conninfo, directory, {"status"});
            expect_status(status, 1);
            expect_contains(status.output, "pending     0001_one");
            expect_contains(status.errors, "1 migration is pending");
        }
        expect(!has_relation(database, "public.atlas_migrations"));
        expect(!has_relation(database, "a"));
    };

    "SELECT on the table is enough, and nothing in it changes"_test = [&] {
        test_database database{*server};
        const auto reader = database.create_role("reader");
        migrations_directory directory;
        directory.add("one", "SELECT 1;\n");
        expect_status(apply_to(database, directory), 0);
        directory.add("two", "SELECT 1;\n");
        const auto rows = database.run("SELECT xmin, * FROM public.atlas_migrations");
        const auto conninfo = database.conninfo({"role=" + reader, "default_transaction_read_only=on"});
        for (const auto &command : readers) {
            const auto refused = run_on(conninfo, directory, {command});
            expect_status(refused, 1);
            expect_contains(refused.errors, "SELECT");
            expect_without(refused.errors, "INSERT");
            expect_without(refused.errors, "UPDATE");
            expect_contains(refused.errors, reader);
            expect_contains(refused.errors, "public.atlas_migrations");
            expect_without(refused.output, "pending"); // not an empty history
        }
        database.run("GRANT SELECT ON public.atlas_migrations TO " + reader);
        const auto plan = run_on(conninfo, directory, {"plan"});
        expect_status(plan, 0);
        expect_contains(plan.output, "0002_two");
        expect_without(plan.output, "0001_one");
        expect_status(run_on(conninfo, directory, {"status"}), 1);
        expect(eq(database.run("SELECT xmin, * FROM public.atlas_migrations"), rows));

        database.run("REVOKE USAGE ON SCHEMA public FROM PUBLIC");
        for (const auto &command : readers) {
            const auto refused = run_on(conninfo, directory, {command});
            expect_status(refused, 1);
            expect_contains(refused.errors, "USAGE");
        }
    };

    "a table that belongs to another role is refused"_test = [&] {
        test_database database{*server};
        const auto planter = database.create_role("planter");
        migrations_directory directory;
        directory.add("one", "SELECT 1;\n");
        expect_status(apply_to(database, directory), 0);
        database.run("GRANT CREATE ON SCHEMA public TO " + planter + "; ALTER TABLE public.atlas_migrations OWNER TO " +
                     planter);
        for (const auto &command : readers) {
            const auto result = run_on(database, directory, {command});
            expect_status(result, 1);
            expect_contains(result.errors, planter);
        }
    };
};

ut::suite<"migrate/plan and status: another runner"> migrate_plan_status_runner_suite = [] {
    using namespace ut;
    using namespace plan_status_fixture;

    const auto server = atlas_test::conninfo();
    if (!server) {
        return;
    }

    "an unfinished migration may still be running while another session has the lock"_test = [&] {
        const test_database database{*server};
        const test_database elsewhere{*server};
        migrations_directory directory;
        directory.add("one", "SELECT 1;\n");
        expect_status(apply_to(database, directory), 0);

        const auto expect_running = [&](int status, bool is_running) {
            for (const auto &command : readers) {
                // It does not wait for the lock, or this would never end.
                const auto result = run_on(database, directory, {command});
                expect_status(result, status);
                expect(eq((result.output + result.errors).contains("may still be running"), is_running))
                    << result.output << result.errors;
            }
        };
        auto runner = database.connect();
        runner.run(std::string{take_lock});
        expect_running(0, false);
        leave_unfinished(database);
        expect_running(1, true);
        runner.run(std::string{give_lock});
        expect_running(1, false);
        // The lock of another database, and other locks of this one, say nothing.
        auto other = elsewhere.connect();
        other.run(std::string{take_lock});
        runner.run("SELECT pg_advisory_lock(418565087604), pg_advisory_lock(97, 1953259891)");
        expect_running(1, false);
    };
};
