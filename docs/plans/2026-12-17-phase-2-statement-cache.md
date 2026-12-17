# Prepared Statement Cache Implementation Plan (Phase 2, PR 4)

> **As delivered:** targeted `update<Entity>()` and `remove<Entity>()` do not use the cache, and entity updates and removals return the columns they use. The [design](../specs/2026-12-15-phase-2-typed-queries-design.md) explains why.

**Goal:** CRUD and typed queries reuse statements prepared on their connection, within a bound that a benchmark justifies.

**Architecture:** Each `async_connection` owns a least-recently-used map from SQL text to statement name. A new `execute_prepared()` beside `execute()` uses it, on the connection, the lease, the pool, the transaction and the database. The runtime layer calls only `execute_prepared()`. `LIMIT` and `OFFSET` become parameters, so a page number does not create a statement.

**Tech Stack:** C++23, Boost.Asio coroutines, libpq 18, boost.ut 2.3.1, CMake/CTest.

**Spec:** `docs/specs/2026-12-15-phase-2-typed-queries-design.md`, delivery step 4. The branch `feat/phase-2-statement-cache` starts from `feat/phase-2-operators`, which holds steps 2 and 3.

## Global Constraints

- Fallible calls return `std::expected<T, pg::error>`; nothing throws.
- New public functions are `[[nodiscard]]`. No libpq types in public headers.
- The code must build with GCC 14, and with Clang 23 targeting macOS 15.
- Do not run `make fix-format`; format only files this plan creates.

Commands, from the repository root:

```bash
export PKG_CONFIG_PATH=/opt/homebrew/opt/postgresql@18/lib/postgresql/pkgconfig
export ATLAS_TEST_CONNINFO="host=localhost port=5432 user=<user> dbname=test_atlas_p2_cache"
BUILD="cmake --build --preset dev -j 5"
SUITE=./build/dev/bin/atlas_test_suite
```

## Review Focus

1. A coroutine cancelled while a prepare or a close is in flight. Expected: the cache never names a statement the server may not have, and the abandoned statement is closed later. (Task 3)
2. A cached statement that fails for an ordinary reason, such as a unique violation. Expected: the error is returned once, nothing runs twice, and the entry stays. (Task 3)
3. `0A000` raised by the query itself rather than by a stale plan. Expected: at most one retry, then the error. (Task 3)
4. A connection behind a transaction pooler with the cache left on by mistake. Expected: an error, never another client's statement under the same name. (Task 2)
5. A connection that is replaced or moved. Expected: the new one starts empty; a moved one keeps its entries. (Task 3)
6. `limit()` above the range of `bigint`. Expected: `invalid_argument` when rendered. (Task 1)

---

### Task 1: `LIMIT` and `OFFSET` as parameters

**Files:** Modify `include/atlas/query/select.hpp`; tests in `test/src/query/test_select.cpp`, `test/src/runtime/test_select.cpp`.

Decisions: they are bound as `bigint`, after every other parameter. A value above its range records `invalid_argument`. The constant `LIMIT 2` of a primary-key lookup stays in the SQL, because it never varies.

- [ ] **Step 1: Change the tests** that pin `LIMIT 50 OFFSET 10` to placeholders and parameters, let `recording_owner` keep the parameters, and add the out-of-range case for both.
- [ ] **Step 2: Run `$BUILD && $SUITE`.** Expected: FAIL.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run `$BUILD && $SUITE`.** Expected: exit 0.
- [ ] **Step 5: Commit** `feat: send LIMIT and OFFSET as parameters`

### Task 2: Cache bookkeeping

**Files:** Create `src/async/detail/statement_cache.hpp`, `test/async/test_statement_cache.cpp`.

**Interfaces, in `namespace atlas::detail`:**

```cpp
class statement_cache {                       // no I/O, no libpq
    statement_cache(std::size_t capacity, int backend_pid);
    auto find(std::string_view sql) -> const std::string *;   // marks it as most recently used
    auto begin_prepare() -> std::string;                      // a new name, counted as abandoned until...
    void finish_prepare(std::string_view sql, std::string name); // ...the server acknowledged it; may evict
    void discard(std::string_view sql);                       // closes it later
    void forget_abandoned(std::string_view name);             // the server no longer has it
    auto next_abandoned() const -> const std::string *;       // one to close, or nullptr
    auto enabled() const -> bool;  auto size() const -> std::size_t;
};
```

Decisions:
- A name is never reused on a connection. It is `atlas_<backend pid>_<n>`: if connections share a server session behind a pooler, they do not share names.
- Evicted, discarded and half-prepared statements go to one list, and are closed from it one at a time. That makes cancellation safe at every suspension point.

- [ ] **Step 1: Write failing tests:** hit and miss; least recently used goes first, with `find` refreshing; an unfinished prepare is abandoned; a discarded entry misses and is abandoned; names are unique, also across backend pids; capacity 0 is disabled.
- [ ] **Step 2: Run `$BUILD`.** Expected: FAIL.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run `$BUILD && $SUITE`.** Expected: exit 0.
- [ ] **Step 5: Commit** `feat: track prepared statements per connection`

### Task 3: `execute_prepared()`

**Files:** Modify `async_connection`, `pool`, `pool_config`, `transaction` (headers and sources), `runtime/database.hpp`, `runtime/session.hpp`; create `test/async/test_execute_prepared.cpp`; extend `test/src/runtime/test_session.cpp`.

**Interfaces:**

```cpp
// On async_connection, pool_connection, pool, transaction and database, as execute():
auto execute_prepared(std::string_view sql, std::span<const char *const> params) -> pg_awaitable<pg::result>;
std::size_t pool_config::statement_cache_size = default_statement_cache_size;
async_connection::connect(executor, connstr, cleanup_budget, std::size_t statement_cache_size = default_statement_cache_size);
```

Decisions:
- With the cache off, `execute_prepared()` is `execute()`.
- A miss prepares, records, closes what was abandoned, then executes: each is its own round trip.
- `0A000` or `26000` from a **cached** statement drops the entry. If the server then reports no open transaction, the statement is prepared again and retried once. A statement prepared by the same call is never retried.
- Default size until Task 4: 128.

- [ ] **Step 1: Write failing tests,** live, observing `pg_prepared_statements` on one connection: reuse; raw `execute()` prepares nothing; eviction closes the statement on the server; size 0 prepares nothing; column type altered between calls, and `DEALLOCATE ALL`, outside a transaction (succeeds) and inside one (returns the SQLSTATE, works after rollback); a syntax error is not recorded and returns the same code as `execute()`; Review Focus 2, 3 and 5; Review Focus 1 with `with_timeout` over a prepare blocked by a lock; CRUD, select and targeted statements reuse statements through a session and its transaction.
- [ ] **Step 2: Run `$BUILD`.** Expected: FAIL.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run `$BUILD && ctest --preset dev`.** Expected: 7 of 7.
- [ ] **Step 5: Commit** `feat: reuse prepared statements in CRUD and typed queries`

### Task 4: Benchmark and default size

**Files:** Create `benchmark/CMakeLists.txt`, `benchmark/statement_cache.cpp`; modify `cmake/StandardSettings.cmake`, `CMakeLists.txt`, `pool_config.hpp`.

Option `ATLAS_ENABLE_BENCHMARKS`, off by default; target `atlas_benchmark`, no new dependencies. It reads `ATLAS_BENCH_CONNINFO`, creates `atlas_phase2_bench` and drops it at the end. Cases, each with the cache off and on, interleaved: primary-key `find`, a filtered and ordered `select`, and `in()` with more list lengths than the bound, which is the worst case. It prints the median and the 95th percentile.

- [ ] **Step 1: Write it and run it** three times in Release. Expected: the three runs agree on which side wins each case.
- [ ] **Step 2: Choose the default.** If the first two cases do not gain, it is zero.
- [ ] **Step 3: Commit** `feat: benchmark the prepared statement cache`

### Task 5: Documentation and full verification

- [ ] **Step 1: Update `README.md`** ("Prepared statements", "Current boundaries", benchmark command) and the project guide.
- [ ] **Step 2: Run the suite under `asan`**, then the macOS CI job in `build/ci15` (Release, target 15.0). Expected: exit 0, and all pass.
- [ ] **Step 3: Compile the changed sources with `g++-16`.** Expected: no warning that the base commit does not give.
- [ ] **Step 4: Commit** `docs: describe the prepared statement cache`, drop the test database and delete the build directories this plan created.
