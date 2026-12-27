# CLAUDE.md

Atlas is an async C++26 client library for PostgreSQL, built on Boost.Asio and libpq.

## Build and test

```bash
cmake --preset dev                                              # writes to build/dev
cmake --build --preset dev --target atlas_test_suite -j 4
ATLAS_TEST_CONNINFO="host=localhost dbname=<db>" ./build/dev/bin/atlas_test_suite
ctest --preset dev                                              # everything; build all targets first
```

- Set `ATLAS_TEST_CONNINFO` when a change touches `src/async`, `src/pg` or `include/atlas/runtime`. Without it, the tests that need a server skip and the run still passes.
- All unit tests are one ctest entry, `atlas_test_suite`, so `ctest -R <test name>` matches nothing. `ctest -N` lists the entries; the others check packaging and code that must not compile (`test/cmake/`).
- `tsan` has configure and build presets but no test preset: run `ctest --test-dir build/tsan`.
- `make test`, `make docs`, `make install` and `make clean` delete all of `build/`, including every preset's build. Use the presets instead.
- Run the tests for what you changed once, and the full `ctest` once at the end. Don't rerun passing tests or run benchmarks unless asked. For hard-to-reproduce bugs and concurrency changes, check as much as you need.

CI is stricter than a local macOS build:
- Ubuntu uses GCC 16 and Boost 1.83; macOS uses Homebrew's newer Boost. Boost 1.83 mishandles cancellation inside a nested `co_spawn(..., use_awaitable)`: the exception escapes `io_context::run()` and the parent never resumes. Don't rely on cancellation crossing that boundary, even if it passes on macOS.
- A warning in `src/` or in a header it uses stops the CI build, but not a local one. Use the `warnings-as-errors` preset to get the same locally. Some of the warnings exist only in GCC.
- Configuring needs GCC 16, Clang 21 or Apple Clang 21, CMake 3.30 (4.3 with Apple Clang) and libpq 18, or newer. `cmake/CompilerBaseline.cmake` rejects compilers without C++26 structured binding packs.
- Homebrew does not put libpq on pkg-config's search path. If `libpq>=18` is not found, set `PKG_CONFIG_PATH=/opt/homebrew/opt/postgresql@18/lib/postgresql/pkgconfig` for both `cmake` and `ctest`.

## Formatting

A hook formats the lines you change in C++ files. Don't run `make fix-format` or `clang-format -i` on whole files: the committed formatting predates current clang-format versions, so either one buries your change in unrelated edits.

## Conventions

- Fallible operations return `std::expected<T, pg::error>`; pass errors on with `co_return std::unexpected(res.error())`. Don't throw or drop errors, because callers are promised that database failures are not exceptions. The one exception is cancellation, which `pool.cpp` rethrows as Asio's `operation_aborted`, as Asio itself would.
- Keep `libpq-fe.h` out of `include/`, because libpq is a private dependency. Use PIMPL or a forward declaration, as in `async_connection.hpp`.
- Mark new public functions `[[nodiscard]]`. Take read-only strings as `std::string_view`.

## Invariants that are easy to break

- **Column order:** DDL, SELECT lists, parameter arrays and row decoding all rely on `for_each_column` and `detail::try_for_each_column` visiting columns in declaration order. Nothing checks this at runtime.
- **`execute_prepared()` or `execute()`:** use `execute_prepared()` only for SQL that returns every column its parameters are written to or compared with. Otherwise PostgreSQL cannot detect a statement prepared before a column changed type, and may round or shift values. Targeted `update`/`remove` return no columns, so they use `execute()`.
- **Statement cache:** a name counts as abandoned until the server acknowledges its prepare. This keeps the cache correct when a coroutine is cancelled part-way.
- **Lifetimes (SPEC-0012):** `insert`, `find`, `get`, `update` and `remove` of `session` and `session_transaction` build their command before they return, so they are plain functions that pass it to `run()`, never coroutines that take a reference. Nothing is sent until the awaitable is awaited, and errors are its result: an active transaction first (`invalid_state`), then an argument that cannot be encoded. `savepoint`, `rollback_to`, `release_savepoint` and `async_connection::connect` take a `std::string_view` and copy it before they return, in the same way. `with_retry` takes its operation by value and calls that one instance in every attempt; a caller that wants its own object used passes `std::ref`. `execute()` and `execute_prepared()` keep references to the SQL and the parameters. In every case the object that runs the operation must stay alive, unmoved, until the awaitable finishes.
- **`with_timeout`:** use the overload that takes the connection whenever the connection is used again. The others leave the query running on the server and its results queued.
- **Values in SQL:** convert them only through `postgres_codec<T>`, and pair a column with a value only through `make_operand` / `make_assignment`, which is where type and range checks happen.

## Specs and issues

Specs follow [KDD](https://github.com/jdiego/kdd): `kdd:scribe` drafts a settled decision, and `kdd:dispatch` catalogs the approved draft, opens its issues and writes the PR body. Drafts have no id and go in `docs/specs/drafts/` as `YYYY-MM-DD-<slug>.md`.

Designs are in `docs/specs/` as `SPEC-NNNN-<slug>.md`; `docs/specs/index.md` is generated, so don't edit it by hand. Plans are in `docs/plans/`. Issues are in `jdiego/atlas` and use the labels `kdd:tracking`, `kdd:delivery`, `kdd:follow-up` and `kdd:decision-needed`.
