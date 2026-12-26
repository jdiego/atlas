#pragma once

// What the tests of the commands that connect to a database share.

#include "migrations_directory.hpp"
#include "test_database.hpp"

#include <boost/ut.hpp>

#include <chrono>
#include <cstddef>
#include <format>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace migrate_test {

using words = std::vector<std::string>;

// Runs a command such as {"adopt", "0001_initial"} on a database.
[[nodiscard]] inline auto run_on(const std::string &conninfo, const migrations_directory &directory, words arguments)
    -> command_result {
    arguments.append_range(words{"--database", conninfo});
    return directory.run(arguments, {});
}

[[nodiscard]] inline auto run_on(const test_database &database, const migrations_directory &directory, words arguments)
    -> command_result {
    return run_on(database.conninfo(), directory, std::move(arguments));
}

[[nodiscard]] inline auto apply_to(const std::string &conninfo, const migrations_directory &directory,
                                   const words &options = {}) -> command_result {
    words arguments{"apply"};
    arguments.append_range(options);
    return run_on(conninfo, directory, std::move(arguments));
}

[[nodiscard]] inline auto apply_to(const test_database &database, const migrations_directory &directory,
                                   const words &options = {}) -> command_result {
    return apply_to(database.conninfo(), directory, options);
}

inline void expect_contains(const std::string &text, std::string_view part) {
    boost::ut::expect(text.contains(part)) << "no \"" << part << "\" in:\n" << text;
}

inline void expect_without(const std::string &text, std::string_view part) {
    boost::ut::expect(!text.contains(part)) << "\"" << part << "\" is in:\n" << text;
}

[[nodiscard]] inline auto occurrences(std::string_view text, std::string_view part) -> std::size_t {
    std::size_t count = 0;
    for (auto found = text.find(part); found != std::string_view::npos; found = text.find(part, found + 1)) {
        ++count;
    }
    return count;
}

// The rows of the history: "1|0001_initial|t\n", with whether each one finished.
[[nodiscard]] inline auto history(const test_database &database) -> std::string {
    return database.run("SELECT number, name, applied_at IS NOT NULL FROM public.atlas_migrations ORDER BY number");
}

[[nodiscard]] inline auto has_relation(const test_database &database, std::string_view name) -> bool {
    return database.run(std::format("SELECT to_regclass('{}') IS NOT NULL", name)) == "t\n";
}

// Makes the newest migration that a database has unfinished.
inline void leave_unfinished(const test_database &database) {
    database.run("UPDATE public.atlas_migrations SET applied_at = NULL"
                 " WHERE number = (SELECT max(number) FROM public.atlas_migrations)");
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

inline constexpr std::string_view take_lock = "SELECT pg_advisory_lock(418565087603)";
inline constexpr std::string_view give_lock = "SELECT pg_advisory_unlock(418565087603)";

} // namespace migrate_test
