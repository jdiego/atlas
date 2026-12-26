// The `apply` command before it reaches a server (SPEC-0011, rules 1 to 5). No test here
// needs one: test_apply_server.cpp has those that do.
#include <boost/ut.hpp>

#include "atlas/pg/error.hpp"
#include "migrations_directory.hpp"

#include <string>
#include <vector>

namespace ut = boost::ut;

namespace apply_fixture {

using migrate_test::command_result;
using migrate_test::expect_status;
using migrate_test::migrations_directory;

using words = std::vector<std::string>;

// Nothing listens on this port.
const std::string no_server = "host=127.0.0.1 port=1 dbname=atlas_absent user=atlas_absent";

[[nodiscard]] auto run_apply(const migrations_directory &directory, words options) -> command_result {
    options.insert(options.begin(), "apply");
    return directory.run(options, {});
}

} // namespace apply_fixture

ut::suite<"migrate/apply: command line"> migrate_apply_command_line_suite = [] {
    using namespace ut;
    using namespace apply_fixture;

    "a wrong command line gives the status 2 and the usage"_test = [] {
        migrations_directory directory;
        directory.add("initial", "SELECT 1;\n");
        for (const words &options : std::vector<words>{
                 {"more"},
                 {"--empty"},
                 {"--retry"},
                 {"--retry", "0001_initial", "--retry", "0001_initial"},
                 {"--database"},
                 {"--directory"},
                 {"--lock-timeout"},
                 {"--lock-timeout", ""},
                 {"--lock-timeout", "-1"},
                 {"--lock-timeout", "+1"},
                 {"--lock-timeout", "1.5"},
                 {"--lock-timeout", "10s"},
                 {"--lock-timeout", " 1"},
                 {"--lock-timeout", "2147484"}, // more milliseconds than lock_timeout can hold
                 {"--lock-timeout", "99999999999999999999"},
                 {"--database", no_server, "--database", no_server},
             }) {
            const auto result = run_apply(directory, options);
            expect_status(result, 2);
            expect(result.errors.contains("--lock-timeout <seconds>")) << result.errors;
            expect(result.errors.contains("--retry <migration>")) << result.errors;
            expect(result.output.empty()) << result.output;
        }
    };

    "a password in the wrong place of the command line is not printed"_test = [] {
        migrations_directory directory;
        directory.add("initial", "SELECT 1;\n");
        const std::string uri = "postgresql://ana:hunter2@localhost/app";
        for (const words &arguments : std::vector<words>{
                 {"apply", uri},
                 {"apply", "--database=" + uri},
                 {"apply", "-d" + uri},
                 {"apply", "--lock-timeout", uri},
                 {"apply", "--retry=" + uri},
                 {"apply", "--database", uri, uri},
                 {uri},
             }) {
            const auto result = directory.run(arguments, {});
            expect_status(result, 2);
            expect(!(result.errors + result.output).contains("hunter2")) << result.errors;
        }
    };
};

ut::suite<"migrate/apply: files"> migrate_apply_files_suite = [] {
    using namespace ut;
    using namespace apply_fixture;

    "a directory that does not exist or has no migrations is an error"_test = [] {
        const migrations_directory directory;
        for (const bool exists : {false, true}) {
            if (exists) {
                directory.write("README.md", "How to write a migration");
            }
            const auto result = run_apply(directory, {"--database", no_server});
            expect_status(result, 1);
            expect(result.errors.contains(directory.path().string())) << result.errors;
            expect(result.errors.contains(exists ? "has no migrations" : "does not exist")) << result.errors;
        }
    };

    "the files are checked before it connects, as check does"_test = [] {
        migrations_directory directory;
        directory.add("initial", "SELECT 1;\n");
        directory.add("fill", "-- atlas: todo\nSELECT 1;\n");
        directory.add("more", "SELECT 1;\n-- atlas: next\n");
        const auto result = run_apply(directory, {"--database", no_server});
        expect_status(result, 1);
        expect(eq(result.errors, std::string{"\"0002_fill/up.sql\", line 1: a step is not written yet\n"
                                             "\"0003_more/up.sql\", line 3: section 2 has no statement\n"}));
        expect(result.output.empty()) << result.output;
    };

    "--directory says where the migrations are"_test = [] {
        migrations_directory directory;
        directory.add("initial", "SELECT 1;\n");
        const migrations_directory other;
        const auto result = run_apply(directory, {"--directory", other.path().string(), "--database", no_server});
        expect_status(result, 1);
        expect(result.errors.contains(other.path().string())) << result.errors;
    };

    "--retry needs a migration that is in the directory"_test = [] {
        migrations_directory directory;
        directory.add("initial", "SELECT 1;\n");
        directory.add("more", "SELECT 1;\n");
        for (const std::string name : {"0003_later", "0002", "2", "more", "0002_mor"}) {
            const auto result = run_apply(directory, {"--retry", name, "--database", no_server});
            expect_status(result, 1);
            expect(result.errors.contains("\"" + name + "\"")) << result.errors;
            // An example of what it takes.
            expect(result.errors.contains("0002_more")) << result.errors;
            expect(!result.errors.contains("connecting")) << result.errors;
            expect(result.output.empty()) << result.output;
        }
        for (const std::string name : {"", "postgresql://ana:hunter2@localhost/app"}) {
            const auto result = run_apply(directory, {"--retry", name, "--database", no_server});
            expect_status(result, 1);
            expect(result.errors.contains("--retry")) << result.errors;
            expect(!result.errors.contains("hunter2")) << result.errors;
        }
        const auto found = run_apply(directory, {"--retry", "0001_initial", "--database", no_server});
        expect_status(found, 1);
        expect(found.errors.contains("connecting to the database")) << found.errors;
    };

    "the mapping does not matter"_test = [] {
        migrations_directory directory;
        directory.add("initial", "SELECT 1;\n");
        const auto result =
            directory.run({"apply", "--database", no_server},
                          std::unexpected(atlas::pg::error{"the mapping is wrong", atlas::pg::errc::mapping_failure}));
        expect_status(result, 1);
        expect(!result.errors.contains("the mapping is wrong")) << result.errors;
        expect(result.errors.contains("connecting to the database")) << result.errors;
    };
};

ut::suite<"migrate/apply: connection"> migrate_apply_connection_suite = [] {
    using namespace ut;
    using namespace apply_fixture;

    "a connection string that is not valid is not printed"_test = [] {
        migrations_directory directory;
        directory.add("initial", "SELECT 1;\n");
        for (const std::string database : {
                 "host=localhost password=hunter2 hunter2",
                 "host=localhost password='hunter2",
                 "password = hunter2 = hunter2",
                 "hunter2",
                 "postgresql://ana:hunter2%zz@localhost/app",
                 "postgresql://ana:hunter2@localhost/app?hunter2",
             }) {
            const auto result = run_apply(directory, {"--database", database});
            expect_status(result, 1);
            expect(eq(result.errors, std::string{"The connection string is not valid.\n"}));
            expect(result.output.empty()) << result.output;
        }
    };

    "without a server the error is that of libpq, without the password"_test = [] {
        migrations_directory directory;
        directory.add("initial", "SELECT 1;\n");
        for (const std::string &database :
             {no_server + " password=hunter2", std::string{"postgresql://ana:hunter2%2F%40@127.0.0.1:1/app"}}) {
            const auto result = run_apply(directory, {"--database", database});
            expect_status(result, 1);
            expect(result.errors.contains("127.0.0.1")) << result.errors;
            expect(!(result.errors + result.output).contains("hunter2")) << result.errors;
        }
    };
};
