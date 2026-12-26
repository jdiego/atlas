// The command line and the files of `plan`, `status` and `adopt` (SPEC-0011, rules 1 to
// 5). No test here needs a server. test_apply.cpp has the same for `apply`.
#include <boost/ut.hpp>

#include "migrations_directory.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace ut = boost::ut;

namespace database_commands_fixture {

using migrate_test::command_result;
using migrate_test::expect_status;
using migrate_test::migrations_directory;

using words = std::vector<std::string>;

// Nothing listens on this port.
const std::string no_server = "host=127.0.0.1 port=1 dbname=atlas_absent user=atlas_absent";

// The commands, each with what it needs.
const std::vector<words> commands{{"plan"}, {"status"}, {"adopt", "0001_initial"}};

[[nodiscard]] auto with(words arguments, const words &more) -> words {
    arguments.append_range(more);
    return arguments;
}

} // namespace database_commands_fixture

ut::suite<"migrate/plan, status and adopt: command line"> migrate_database_command_line_suite = [] {
    using namespace ut;
    using namespace database_commands_fixture;

    "a wrong command line gives the status 2 and the usage"_test = [] {
        migrations_directory directory;
        directory.add("initial", "SELECT 1;\n");
        const auto expect_wrong = [&](const words &arguments) {
            const auto result = directory.run(arguments, {});
            expect_status(result, 2);
            expect(result.errors.contains("adopt <migration> [options]")) << result.errors;
            expect(result.output.empty()) << result.output;
        };
        for (const auto &command : commands) {
            for (const words &options : std::vector<words>{
                     {"0002_more"},
                     {"--empty"},
                     {"--retry", "0001_initial"},
                     {"--lock-timeout", "1"},
                     {"--database"},
                     {"--directory"},
                     {"--database", no_server, "--database", no_server},
                 }) {
                expect_wrong(with(command, options));
            }
        }
        expect_wrong({"adopt"});
        expect_wrong({"adopt", ""});
        expect_wrong({"adopt", "--database", no_server});
    };

    "a password in the wrong place of the command line is not printed"_test = [] {
        migrations_directory directory;
        directory.add("initial", "SELECT 1;\n");
        for (const std::string argument :
             {"postgresql://ana:hunter2@localhost/app", "password=hunter2", "--database=password=hunter2"}) {
            for (const auto &command : commands) {
                const auto result = directory.run(with(command, {argument}), {});
                expect_status(result, 2);
                expect(!(result.errors + result.output).contains("hunter2")) << result.errors;
            }
            const auto result = directory.run({"adopt", argument}, {});
            expect(neq(result.status, 0));
            expect(!(result.errors + result.output).contains("hunter2")) << result.errors;
        }
    };

    "adopt takes the migration before the options and after them"_test = [] {
        migrations_directory directory;
        directory.add("initial", "SELECT 1;\n");
        for (const words &arguments : std::vector<words>{{"adopt", "0001_initial", "--database", no_server},
                                                         {"adopt", "--database", no_server, "0001_initial"}}) {
            const auto result = directory.run(arguments, {});
            expect_status(result, 1);
            expect(result.errors.contains("connecting to the database")) << result.errors;
        }
    };
};

ut::suite<"migrate/plan, status and adopt: files"> migrate_database_files_suite = [] {
    using namespace ut;
    using namespace database_commands_fixture;

    "a directory that does not exist or has no migrations is an error"_test = [] {
        const migrations_directory directory;
        for (const bool exists : {false, true}) {
            if (exists) {
                directory.write("README.md", "How to write a migration");
            }
            for (const auto &command : commands) {
                const auto result = directory.run(with(command, {"--database", no_server}), {});
                expect_status(result, 1);
                expect(result.errors.contains(directory.path().string())) << result.errors;
                expect(result.errors.contains(exists ? "has no migrations" : "does not exist")) << result.errors;
            }
        }
    };

    "the files are checked before it connects"_test = [] {
        migrations_directory directory;
        directory.add("initial", "SELECT 1;\n");
        directory.add("fill", "-- atlas: todo\nSELECT 1;\n");
        for (const auto &command : commands) {
            const auto result = directory.run(with(command, {"--database", no_server}), {});
            expect_status(result, 1);
            expect(eq(result.errors, std::string{"\"0002_fill/up.sql\", line 1: a step is not written yet\n"}));
        }
    };

    "--directory says where the migrations are"_test = [] {
        const migrations_directory directory;
        migrations_directory other;
        other.add("initial", "SELECT 1;\n");
        for (const auto &command : commands) {
            const auto result =
                directory.run(with(command, {"--directory", other.path().string(), "--database", no_server}), {});
            expect_status(result, 1);
            expect(result.errors.contains("connecting to the database")) << result.errors;
        }
    };

    "adopt needs a migration that is in the directory"_test = [] {
        migrations_directory directory;
        directory.add("initial", "SELECT 1;\n");
        directory.add("more", "SELECT 1;\n");
        for (const std::string name : {"0003_later", "0002", "2", "more", "0002_mor"}) {
            const auto result = directory.run({"adopt", name, "--database", no_server}, {});
            expect_status(result, 1);
            expect(result.errors.contains("\"" + name + "\"")) << result.errors;
            // An example of what it takes.
            expect(result.errors.contains("0002_more")) << result.errors;
            expect(!result.errors.contains("connecting")) << result.errors;
        }
        const auto result = directory.run({"adopt", "0002_more/", "--database", no_server}, {});
        expect_status(result, 1);
        expect(result.errors.contains("0002_more")) << result.errors;
    };
};

ut::suite<"migrate/plan, status and adopt: connection"> migrate_database_connection_suite = [] {
    using namespace ut;
    using namespace database_commands_fixture;

    "no error has the password of the connection string"_test = [] {
        migrations_directory directory;
        directory.add("initial", "SELECT 1;\n");
        for (const auto &command : commands) {
            const auto invalid =
                directory.run(with(command, {"--database", "host=localhost password=hunter2 hunter2"}), {});
            expect_status(invalid, 1);
            expect(eq(invalid.errors, std::string{"The connection string is not valid.\n"}));
            expect(invalid.output.empty()) << invalid.output;

            const auto absent = directory.run(with(command, {"--database", no_server + " password=hunter2"}), {});
            expect_status(absent, 1);
            expect(absent.errors.contains("127.0.0.1")) << absent.errors;
            expect(!(absent.errors + absent.output).contains("hunter2")) << absent.errors;
        }
    };
};
