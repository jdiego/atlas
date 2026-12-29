# SPEC-0014 — Remove Unused and Repeated Code

**Status:** Delivered
**Date:** 2026-12-25
**Areas:** build, ci, data-mapper
**Components:** CMakeLists.txt, cmake, test, .github/workflows, include/atlas/runtime, include/atlas/query, include/atlas/postgres
**Related:** SPEC-0002, SPEC-0004, SPEC-0005, SPEC-0008, SPEC-0012, SPEC-0016
**Supersedes:** None
**Tracking:** jdiego/atlas#76
**Approved-by:** Diego Saraiva

---

## Context

Some code in Atlas does nothing, and some exists more than once:

- `spdlog` is downloaded, linked and required from every consumer, but no file uses it.
- `cmake/CompilerWarnings.cmake` defines `set_project_warnings()`, and nothing calls it. The library builds with `-Wall -Wextra -Wpedantic`, set by `test/CMakeLists.txt`, so stricter warnings such as `-Wshadow` and `-Wconversion` never run. With them, GCC warns about Atlas in seven places.
- Apple Clang 21 is a supported compiler ([SPEC-0008](SPEC-0008-cpp26-baseline.md)) that no CI job uses.
- `session` and `session_transaction` define the same operations twice, so each fix is made twice.
- Three functions find the primary key with the same loop, and each result cell has its indices checked twice.
- Several helpers have no user, and many comments repeat the signature under them.

This is maintenance. It is not expected to make Atlas faster or quicker to compile: a prototype showed no measurable difference in compile time.

## Decision

Each of these exists once or not at all, and applications see no difference beyond the ones in rules 2, 7 and 11.

### Rules

1. The SQL, the parameters and the errors of every public operation stay the same, except in rule 7. Every call that an application makes through the README's API still compiles.
2. Atlas does not depend on `spdlog`. An installed package does not look for it.
3. `set_project_warnings()` applies to `atlas` and `atlas_migrate`, privately, when Atlas is the top-level project. Today it ignores the target it is given.
4. The option `ATLAS_WARNINGS_AS_ERRORS` alone decides whether warnings in the libraries are errors, so `test/CMakeLists.txt` no longer sets flags on them. It keeps its flags on the test targets. The build jobs on Ubuntu and macOS turn the option on. A local build without it shows the warnings and goes on.
5. With GCC, the set leaves out `-Wnull-dereference`. In an optimized build it warns about code inside Boost.Asio and the standard library.
6. A CI job builds Atlas and runs its tests with Apple Clang 21 on macOS, without a server, as the present macOS job does with Homebrew Clang.
7. The code that finds and binds a primary key exists once. When several values of an update cannot be encoded, the error is about the first one in declaration order. Today a primary key that fails replaces an earlier error.
8. The typed operations, `insert`, `find`, `get`, `update`, `remove` and `select`, are written once and shared by `session` and `session_transaction`. The two differ only in how they run a statement.
9. Reading a result cell checks its row and column once. An index out of range gives the same error as today.
10. The loops over the columns of a mapped table that build CRUD commands and decode rows stop at the first error through one shared function. The loops in `runtime/select.hpp` and `migrate/describe.hpp` stay as they are, because they go over other things.
11. These are deleted: `member_to_col_ref`, `literal_operand_t`, `serialize_rhs`, and the branch of `CMakeLists.txt` that follows a fatal error.
12. The comment blocks with the headings "What this function does", "Key types involved", "Preconditions", "Postconditions" and "Pitfalls" are deleted. A sentence in one that states a rule or a reason moves to the comment above the declaration.

## Non-goals

- **One template for the comparison and aggregate nodes, and deleting names that only tests use.** Decided in [jdiego/atlas#70](https://github.com/jdiego/atlas/issues/70). [jdiego/atlas#99](https://github.com/jdiego/atlas/pull/99) deleted the names, and the templates are [jdiego/atlas#105](https://github.com/jdiego/atlas/issues/105).
- **Removing functions of `pg::connection`.** Decided in [jdiego/atlas#69](https://github.com/jdiego/atlas/issues/69) and delivered in [jdiego/atlas#100](https://github.com/jdiego/atlas/pull/100).
- **Changing `select_query_impl`**, until a feature needs a new clause.
- **An owning handle for `PGconn` in `async_connection::connect`.** The leak needs an allocation failure, and the order in which Asio and libpq let go of the socket is delicate.
- **A speed target.** Rules 9 and 10 come with a decoding benchmark whose numbers go in the pull request. A slower result does not block it.

## Acceptance

- The existing tests pass without changed expectations, apart from one new test for rule 7.
- A consumer builds and runs against the installed package on a machine without `spdlog`.
- With the option of rule 4, a debug and a release build finish on GCC 16, Homebrew Clang and Apple Clang 21. On Ubuntu that includes Boost 1.83. The installed package exports none of the flags.
- The new CI job reports Apple Clang 21 or newer, and passes.
- `session.hpp` has one definition of each operation in rule 8.
- No name in rule 11 is left in the repository, except in documents under `docs/`. No heading in rule 12 is left in `include/` or `src/`.
- `runtime/crud.hpp` and `postgres/codec.hpp` have no `failure` variable.
- The benchmark for rules 9 and 10 is in `benchmark/`, and the pull request has its numbers from before and after.
