#pragma once

// The commands of a migration program (SPEC-0010, rules 1 to 4, and SPEC-0011):
//
//   make <name>  — writes the next migration: what changed in the mapping since the
//                  newest snapshot
//   check        — fails if the files are not valid, if a step is not written yet, or
//                  if the mapping has a change without a migration
//   apply        — runs the migrations that a database does not have yet, in order, and
//                  records them in the table public.atlas_migrations
//   plan         — shows what apply would run
//   status       — lists every migration and whether a database has it, and fails if one
//                  is not applied
//   adopt <migration>
//                — records a migration and those before it as applied, without running
//                  them
//
// atlas_add_migrations() in CMake builds a program that only calls run_command(). An
// application can also call it. Only `make` and `check` do not connect to a database.

#include "atlas/migrate/schema.hpp"
#include "atlas/pg/error.hpp"

#include <expected>
#include <filesystem>
#include <iosfwd>
#include <span>
#include <string>

namespace atlas::migrate {

// `arguments` is the command line without the name of the program, `mapping` is what
// describe() returned, and `directory` has the migrations. For make and check it does not
// have to exist. The other commands do not use the mapping, and their option --directory
// can name another directory.
//
// Returns the exit status: 0 on success, 1 when there is a problem to fix, and 2 when
// the command line is wrong. Problems are written to `errors`, everything else to
// `output`. The notices of PostgreSQL go to the standard error, where libpq prints them.
[[nodiscard]] auto run_command(std::span<const std::string> arguments, const std::expected<schema, pg::error> &mapping,
                               const std::filesystem::path &directory, std::ostream &output, std::ostream &errors)
    -> int;

} // namespace atlas::migrate
