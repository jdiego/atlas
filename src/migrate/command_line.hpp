#pragma once

// The command line of a migration program (SPEC-0010, rules 2 and 19 to 22, and
// SPEC-0011, rules 1 and 2).

#include "atlas/migrate/generate.hpp"
#include "atlas/pg/error.hpp"

#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace atlas::migrate::detail {

enum class command : std::uint8_t { make, check, apply, plan, status, adopt };

// The options of the commands that connect to a database.
struct database_options {
    // Empty when it is not given: libpq then uses its environment variables.
    std::string database{};
    std::optional<std::string> directory{};
    std::uint32_t lock_timeout_seconds{10}; // for apply
    std::optional<std::string> retry{};     // the unfinished migration that apply runs again
    std::string migration{};                // for adopt
};

struct command_line {
    command selected{};
    // This is for the commands that connect to a database.
    database_options database{};
    // The rest is for make.
    std::string name{};
    renames renamed{};
    bool allow_destructive{};
    bool empty{};
    bool manual{};
};

inline constexpr std::string_view usage =
    R"(usage:
  make <name> [options]  write the next migration; the name has a-z, 0-9 and _
  check                  fail if the files are not valid or do not match the mapping
  apply [options]        run the migrations that the database does not have, in order
  plan [options]         show what apply would run
  status [options]       list every migration and whether the database has it; fail if one is
                         not applied
  adopt <migration> [options]
                         record a migration, such as 0001_initial, and those before it as
                         applied, without running them

options of make:
  --rename-table <old>=<new>           a table that has a new name
  --rename-column <table>.<old>=<new>  a column that has a new name, with its table's new name
  --allow-destructive                  allow dropping tables and columns
  --empty                              write one step by hand, without changes to the mapping
  --manual                             write one step by hand for all the changes

options of apply, plan, status and adopt:
  --database <conninfo>     a libpq connection string or URI; without it, libpq uses its
                            environment variables, such as PGHOST and PGDATABASE
  --directory <path>        where the migrations are, if not where they were at build time

options of apply:
  --lock-timeout <seconds>  how long a statement waits for a lock on a table; 0 waits
                            forever, and without this option it is 10
  --retry <migration>       run an unfinished migration again, after you removed what it left,
                            and then the pending ones after it
)";

[[nodiscard]] auto parse_command_line(std::span<const std::string> arguments) -> std::expected<command_line, pg::error>;

// The option that declares a rename, ready for a shell. Empty when make would read it as
// another rename, because a name has a `.` or a `=`.
[[nodiscard]] auto rename_option(const table_rename &rename) -> std::optional<std::string>;
[[nodiscard]] auto rename_option(const column_rename &rename) -> std::optional<std::string>;

} // namespace atlas::migrate::detail
