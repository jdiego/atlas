# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## What this project is

Atlas is an async C++26 client library for PostgreSQL built on Boost.Asio and libpq. It exposes three layers: a thin synchronous RAII wrapper over libpq (`atlas::pg`), an async Boost.Asio coroutine layer (`atlas::async`), and a compile-time schema/query DSL (`atlas::schema`, `atlas::query`).

## Build

Requires: CMake ≥ 3.25, a C++26 compiler (GCC 16 / Clang 21 / Apple Clang 21+), Boost (headers + Asio), libpq, and pkg-config. CPM fetches remaining deps on first configure.

```bash
# Configure + build + test (development)
cmake --preset dev
cmake --build --preset dev
ctest --preset dev

# Other presets: release, asan, tsan, coverage, warnings-as-errors
# Each writes to build/<preset-name>/

# Makefile shortcuts
make test          # clean build + ctest (Release)
make fix-format    # auto-fix clang-format + cmake-format
make format        # check formatting without fixing
make check         # run cppcheck
make docs          # Doxygen HTML → build/docs/html/index.html
make coverage      # gcov report
```

Speed up clean builds by setting `CPM_SOURCE_CACHE=~/.cache/cpm`.

## Running a single test

Tests use boost::ut (expression-based, no macros). Run specific tests via ctest's `-R` filter:

```bash
ctest --preset dev -R test_retry       # matches test binary or test name
ctest --preset dev -R "schema" -V      # verbose output
```

Or build just the test binary and run it directly:

```bash
cmake --build --preset dev --target atlas_test_suite
./build/dev/test/atlas_test_suite
```

## Benchmark

`benchmark/` is opt-in: configure in Release with `-DATLAS_ENABLE_BENCHMARKS=ON`, then run `atlas_benchmark` with `ATLAS_BENCH_CONNINFO` set. It is the basis for `default_statement_cache_size`.

## Static analysis

```bash
# clang-tidy (configure with -DATLAS_ENABLE_CLANG_TIDY=ON)
cmake --preset dev -DATLAS_ENABLE_CLANG_TIDY=ON
cmake --build --preset dev

# cppcheck (via Makefile)
make check
```

## Architecture

### Layer 1 — `atlas::pg` (synchronous libpq wrapper)

`include/atlas/pg/` and `src/pg/`. Provides `connection`, `result`, `error`, and `types`. All operations return `std::expected<T, pg::error>`. `pg::error` carries a `pg::errc` enum (mapped from SQLSTATE), a message string, and `is_retryable()` (true for `serialization_failure` / `deadlock_detected` / `connection_failure`). Both `connection` and `result` use PIMPL to keep libpq types out of public headers — only `async_connection.hpp` forward-declares `PGconn`/`PGresult` directly.

### Layer 2 — `atlas::async` (Boost.Asio coroutine layer)

`include/atlas/async/` and `src/async/`. All async operations return `asio::awaitable<std::expected<T, pg::error>>`. The convenience alias `pg_awaitable<T>` is defined in `async_connection.hpp`.

Key types and their roles:
- **`async_connection`** — wraps a single `PGconn*` with `asio::posix::stream_descriptor`. Non-blocking connect via `PQconnectStart` + poll. Sends queries with `PQsendQueryParams`; drives the read loop with `async_wait` + `PQconsumeInput`.
- **`execute_prepared`** — beside `execute()` on the connection, lease, pool, transaction and `database`. The runtime layer uses it for CRUD and `select`, whose statements return every column a parameter touches, so that PostgreSQL rejects one prepared before a column changed type. Targeted statements return none and use `execute()`. Each `async_connection` owns a `detail::statement_cache` (`src/async/detail/`), an LRU from SQL text to statement name that does no I/O. A name is listed as abandoned until the server acknowledges its prepare, which keeps the cache correct when a coroutine is cancelled.
- **`pool`** — manages a fixed-size vector of `async_connection`s, serialised by an `asio::strand`. `acquire()` suspends the coroutine if no connection is free; `release()` dispatches to the strand and hands off to waiters if any are queued.
- **`pool_connection`** — RAII lease returned by `pool::acquire()`. Destructor calls `pool::release()` automatically; never call release manually.
- **`transaction`** — RAII transaction wrapping a `pool_connection`. Destructor fire-and-forgets `ROLLBACK` via `co_spawn(..., detached)` if `commit()` was never called.
- **`transaction_options`** — isolation level and access mode, accepted by `session::transaction()`, `database::begin()` and `pool::begin()`. `detail::begin_statement` renders them into `BEGIN`; an unset option keeps the server's default.
- **`with_timeout`** — races an awaitable against `asio::steady_timer` using `awaitable_operators::||`. Returns `pg::errc::query_canceled` if the timer wins. Has a two-arg overload and a three-arg overload that accepts an external `cancellation_slot`.
- **`with_retry`** — retries an operation up to `max_attempts` times on retryable errors, acquiring a fresh connection per attempt (because a serialization failure leaves the connection in an aborted transaction). Uses exponential backoff: `base_delay * 2^attempt`, capped at `max_delay`. Acquires shift via `min(attempt, 20)` to prevent overflow.
- **`async_engine.hpp`** — single convenience re-export header for the entire async layer.

### Layer 3 — `atlas::schema` + `atlas::query` (compile-time DSL)

`include/atlas/schema/` and `include/atlas/query/`. Zero heap allocation — all descriptors are `constexpr`-constructible.

- **`column_t<Entity, MemberPtr, ...Constraints>`** — maps a struct field to a SQL column. `member_ptr` drives DDL generation, parameter binding and row decoding. `has_constraint<C>()` is a fold expression over the constraint pack.
- **`table_t<Entity, ...Columns>`** — aggregates columns. `for_each_column(fn)` visits columns in declaration order, which is the same order used by DDL, SELECT lists and row decoding — preserving this invariant is critical.
- **`storage_t<...Tables>`** — compile-time registry. `get_table<Entity>()` resolves to the matching `table_t` via `consteval` index lookup; static_asserts if the entity is unregistered.
- **`ddl.hpp`** — generates `CREATE TABLE` SQL. Has two overloads: one without storage (emits a TODO comment for `REFERENCES` clauses) and one with storage (resolves foreign key table/column names via `find_column`).
- **`postgres/codec.hpp`** — `postgres_codec<T>` is the only way a value reaches SQL or leaves a row; `decode_row` builds an entity from a `pg::result` row using `for_each_column`.
- **`query/comparison.hpp`** — which values a column can be compared with or set to. Every predicate, operator and `set()` goes through `make_operand` / `make_assignment`; a number out of range for its column fails in `serialize_context::bind_as`.
- **`to_command(storage)`** — on every query builder: renders once into `sql_command` (SQL plus nullable parameters), or returns the `pg::error` that prevented it. `to_sql()` and `params()` each return one half.

### Layer 4 — runtime (`database`, `session`, `session_transaction`)

`include/atlas/runtime/`. Non-template handles over a `pool` that run typed CRUD (`crud.hpp`) and queries.
- **`runtime/select.hpp`** — `entity_select`, returned by `select<Entity>()` on a session or its transaction. `all()`, `first()` and `one()` render before returning, so the awaitable may outlive the builder but not its session.
- **`runtime/targeted.hpp`** — `entity_update` and `entity_remove`, returned by `update<Entity>()` and `remove<Entity>()` without arguments. `statement_scope` makes `execute()` compile only after `where()` or `all_rows()`.

### Error handling convention

Use `std::expected<T, pg::error>` for all fallible operations. Propagate with `if (!res) { co_return std::unexpected(res.error()); }`. Never throw; never silently discard errors.

## Specs and issues

Approved designs live in `docs/specs/` as `SPEC-NNNN-<slug>.md`, listed in the generated `docs/specs/index.md`; implementation plans live in `docs/plans/`. Issues are tracked in `jdiego/atlas` itself, where the four `kdd:*` labels (`kdd:tracking`, `kdd:delivery`, `kdd:follow-up`, `kdd:decision-needed`) exist.

## Code style

Formatting is enforced by `.clang-format` (LLVM-based) and `.clang-tidy` (strict, `*` minus fuchsia/google/zircon/abseil/altera/llvm families). Run `make fix-format` before committing. The PostToolUse hook in `.claude/settings.json` auto-formats C/C++ files on every edit.

All new public API functions must use `[[nodiscard]]`. Prefer `std::string_view` over `const std::string&` for read-only string parameters. Keep libpq types (`PGconn*`, `PGresult*`) out of public headers via PIMPL or forward declarations.
