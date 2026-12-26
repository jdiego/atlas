// How `check` reads an up.sql that a person may have edited (SPEC-0009, rules 9 to 11
// and 15, and SPEC-0010, rules 24 and 32).
#include <boost/ut.hpp>

#include "migrate/up_sql.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace ut = boost::ut;

namespace up_sql_fixture {

using atlas::migrate::detail::read_sections;
using atlas::migrate::detail::section;

// The problems of a file, one on each line.
[[nodiscard]] auto problems(std::string_view up_sql) -> std::string {
    std::string text;
    for (const auto &problem : atlas::migrate::detail::up_sql_problems(up_sql)) {
        text += problem + "\n";
    }
    return text;
}

void expect_valid(std::string_view up_sql) {
    ut::expect(ut::eq(problems(up_sql), std::string{})) << up_sql;
}

} // namespace up_sql_fixture

ut::suite<"migrate/up_sql"> migrate_up_sql_suite = [] {
    using namespace ut;
    using namespace up_sql_fixture;

    "the marker splits the file into sections"_test = [] {
        const std::vector<section> expected{{.line = 1, .text = "SELECT 1;\n"}, {.line = 3, .text = "\nSELECT\n2;\n"}};
        const bool is_split = read_sections("SELECT 1;\n-- atlas: next\n\nSELECT\n2;\n") == expected;
        expect(is_split);
        // Nothing is lost without a line ending at the end of the file.
        const bool is_split_without_end = read_sections("SELECT 1;\n-- atlas: next\n\nSELECT\n2;") == expected;
        expect(is_split_without_end);
    };

    "a file with Windows line endings has the same sections"_test = [] {
        const bool is_same = read_sections("SELECT 1;\r\n-- atlas: next\r\nSELECT 2;\r\n") ==
                             read_sections("SELECT 1;\n-- atlas: next\nSELECT 2;\n");
        expect(is_same);
        expect(eq(read_sections("SELECT 1;\r\n-- atlas: next\r\nSELECT 2;\r\n").size(), 2_ul));
        expect_valid("-- atlas: destructive\r\nSELECT 1;\r\n-- atlas: next\r\nSELECT 2;\r\n");
    };

    "comments, blanks and several statements in a section are accepted"_test = [] {
        expect_valid("\n-- a comment\nSELECT 1;\nSELECT 2;\n\n-- atlas: next\n\n  -- more\nSELECT 3;\n-- the end\n");
        expect_valid("SELECT 1; -- atlas: next\n");
        expect_valid("-- about atlas: next\nSELECT 1;\n");
        expect_valid("SELECT 1;\n-- atlas: next  \t\nSELECT 2");
    };

    "an instruction must be spelled exactly"_test = [] {
        expect(eq(problems("SELECT 1;\n-- atlas: nxt\nSELECT 2;\n"),
                  std::string{"line 2: unknown instruction \"-- atlas: nxt\"\n"}));
        for (const std::string line : {"--atlas: next", " -- atlas: next", "-- Atlas: next", "-- atlas: NEXT",
                                       "--  atlas:next", "-- atlas: next 2", "-- atlas:"}) {
            expect(
                eq(problems("SELECT 1;\n" + line + "\nSELECT 2;\n"), "line 2: unknown instruction \"" + line + "\"\n"));
        }
        // PostgreSQL also ends a comment at a carriage return.
        expect(eq(problems("SELECT 1; -- note\r--atlas: next\r"),
                  std::string{"line 2: unknown instruction \"--atlas: next\"\n"}));
    };

    "a section without a statement is refused"_test = [] {
        expect(eq(problems(""), std::string{"line 1: section 1 has no statement\n"}));
        expect(eq(problems("-- atlas: next\nSELECT 1;\n"), std::string{"line 1: section 1 has no statement\n"}));
        expect(eq(problems("SELECT 1;\n-- atlas: next\n"), std::string{"line 3: section 2 has no statement\n"}));
        expect(eq(problems("SELECT 1;\n-- atlas: next\n \n-- later\n/* never\n */\n-- atlas: next\nSELECT 2;"),
                  std::string{"line 3: section 2 has no statement\n"}));
        expect(eq(problems("/* open /* nested */ SELECT 1;"), std::string{"line 1: section 1 has no statement\n"}));
    };

    "a section cannot start with a transaction command"_test = [] {
        for (const std::string word : {"BEGIN", "START", "COMMIT", "END", "ROLLBACK", "ABORT"}) {
            expect(eq(problems(word + ";"),
                      "line 1: section 1 starts with " + word + ", but up.sql cannot control the transaction\n"));
        }
        // The line is that of the section, which a comment can precede.
        expect(eq(problems("SELECT 1;\n-- atlas: next\n\n-- done\n/* a /* b */ c */ commit\n;\n"),
                  std::string{"line 3: section 2 starts with COMMIT, but up.sql cannot control the transaction\n"}));
        expect(eq(problems("Start Transaction;"),
                  std::string{"line 1: section 1 starts with START, but up.sql cannot control the transaction\n"}));
        expect(eq(problems("\xEF\xBB\xBF"
                           "BEGIN;"),
                  std::string{"line 1: section 1 starts with BEGIN, but up.sql cannot control the transaction\n"}));
        expect_valid("SELECT 1; COMMIT;"); // Atlas does not read the rest
        expect_valid("commits_everything();\n-- atlas: next\nend_1;\n-- atlas: next\nabort$;");
    };

    "destructive and no-transaction come before the first statement"_test = [] {
        expect_valid("-- atlas: destructive\nDROP TABLE a;\n-- atlas: next\nDROP TABLE b;\n");
        expect_valid("-- why\n\n-- atlas: no-transaction\n-- atlas: destructive\nDROP INDEX CONCURRENTLY a;\n");
        expect_valid("\xEF\xBB\xBF-- atlas: no-transaction\nVACUUM;\n");
        for (const std::string name : {"destructive", "no-transaction"}) {
            const auto line = "-- atlas: " + name;
            const auto problem = "\"" + line + "\" must come before the first statement\n";
            expect(eq(problems("SELECT 1;\n" + line + "\n"), "line 2: " + problem));
            expect(problems("SELECT 1;\n-- atlas: next\n" + line + "\nSELECT 2;\n").contains("line 3: " + problem));
        }
    };

    "a file outside a transaction has one section"_test = [] {
        expect(eq(problems("-- atlas: no-transaction\nVACUUM a;\n-- atlas: next\nVACUUM b;\n"),
                  std::string{"line 1: a file with \"-- atlas: no-transaction\" must have one section, not 2\n"}));
    };

    "runs_without_transaction tells which file has the instruction"_test = [] {
        using atlas::migrate::detail::runs_without_transaction;
        expect(runs_without_transaction("-- why\r\n-- atlas: no-transaction \r\nVACUUM;\r\n"));
        expect(!runs_without_transaction("-- atlas: destructive\nDROP TABLE a; -- atlas: no-transaction\n"));
    };

    "is_destructive tells which file has the instruction"_test = [] {
        using atlas::migrate::detail::is_destructive;
        expect(is_destructive("-- why\r\n-- atlas: destructive \r\nDROP TABLE a;\r\n"));
        expect(!is_destructive("-- atlas: no-transaction\nDROP TABLE a; -- atlas: destructive\n"));
    };

    "read_warnings gives the warning comments of every section"_test = [] {
        using atlas::migrate::detail::read_warnings;
        const auto warnings = read_warnings("-- atlas: destructive\r\n-- warning: one \r\nSELECT 1; -- warning: no\r\n"
                                            "-- atlas: next\r\n-- why\r\n-- warning: two\r\nSELECT 2;\r\n");
        expect(warnings == std::vector<std::string>{"-- warning: one", "-- warning: two"});
        expect(read_warnings("SELECT 1;\n").empty());
        // The text goes to a terminal, so a control character cannot stay as it is.
        expect(read_warnings("-- warning: \x1b[2Jgone\nSELECT 1;\n") ==
               std::vector<std::string>{"\"-- warning: \\x1B[2Jgone\""});
    };

    "every step that is not written is reported"_test = [] {
        expect(eq(problems("-- atlas: todo\n-- Fill it.\nSELECT 1;\n-- atlas: next\nSELECT 2;\n-- atlas: todo \r\n"),
                  std::string{"line 1: a step is not written yet\nline 6: a step is not written yet\n"}));
    };
};
