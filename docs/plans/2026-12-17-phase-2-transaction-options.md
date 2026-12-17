# Transaction Options Implementation Plan (Phase 2, PR 3)

**Goal:** Choose the isolation level and access mode when a transaction starts, from a session, a `database` or a pool.

**Architecture:** A small value type, `transaction_options`, travels from `session::transaction()` through `database::begin()` to `pool::begin()`. The pool renders it into the `BEGIN` statement, so the options and the transaction start in one round trip.

**Tech Stack:** C++23, Boost.Asio coroutines, libpq 18, boost.ut 2.3.1, CMake/CTest.

**Spec:** `docs/specs/2026-12-15-phase-2-typed-queries-design.md`, delivery step 3. The statement cache belongs to the next plan. The branch `feat/phase-2-transaction-options` starts from `feat/phase-2-operators`, which is not merged yet.

## Global Constraints

- Fallible calls return `std::expected<T, pg::error>`; nothing throws.
- New public functions are `[[nodiscard]]`. No libpq types in public headers.
- The code must build with GCC 14, and with Clang 23 targeting macOS 15.
- Do not run `make fix-format`; format only files this plan creates.

Commands, from the repository root:

```bash
export PKG_CONFIG_PATH=/opt/homebrew/opt/postgresql@18/lib/postgresql/pkgconfig
export ATLAS_TEST_CONNINFO="host=localhost port=5432 user=<user> dbname=test_atlas_p2_txoptions"
BUILD="cmake --build --preset dev -j 5"
SUITE=./build/dev/bin/atlas_test_suite
```

## Review Focus

1. A pooled connection used with options, then used again without them. Expected: the second transaction has the server's defaults. (Task 2)
2. An option value outside its enum, such as one cast from a configuration integer. Expected: `invalid_argument`, never a transaction weaker than the one asked for. (Task 2)
3. `COMMIT` of a serializable transaction fails with `40001`. Expected: a retryable error, and the session can start the next attempt. (Task 2)
4. A write refused in a read-only transaction. Expected: `read_only_transaction`, not retryable, and the session works after a rollback. (Tasks 1 and 2)

---

### Task 1: Error code for writes in a read-only transaction

**Files:** Modify `include/atlas/pg/error.hpp`; test in `test/src/connection_test.cpp`.

**Interfaces:** `errc::read_only_transaction`, from SQLSTATE `25006`. `is_retryable()` is false for it.

- [ ] **Step 1: Write the failing test** beside the existing `sqlstate_to_errc` checks.
- [ ] **Step 2: Run `$BUILD`.** Expected: FAIL, no such enumerator.
- [ ] **Step 3: Implement.** Append the enumerator, so existing values do not change.
- [ ] **Step 4: Run `$BUILD && $SUITE`.** Expected: exit 0.
- [ ] **Step 5: Commit** `feat: report writes in a read-only transaction`

### Task 2: Options on `BEGIN`

**Files:**
- Create: `include/atlas/async/transaction_options.hpp`, `test/src/runtime/test_transaction_options.cpp`
- Modify: `async/pool.hpp`, `src/async/pool.cpp`, `async/async_engine.hpp`, `runtime/database.hpp`, `runtime/session.hpp`

**Interfaces, in `namespace atlas`:**

```cpp
enum class isolation_level { read_committed, repeatable_read, serializable };
enum class access_mode { read_write, read_only };
struct transaction_options {
    std::optional<isolation_level> isolation{};
    std::optional<access_mode> access{};
};
auto detail::begin_statement(const transaction_options &) -> std::expected<std::string, pg::error>;
// Each gains a last parameter `transaction_options options = {}`:
pool::begin, database::begin, session::transaction
```

Decisions:
- No `read_uncommitted`: PostgreSQL runs it as `read_committed`, so the name would promise something the server does not do.
- `begin_statement` runs before a connection is acquired. With no options it returns exactly `BEGIN`.

- [ ] **Step 1: Write failing tests.** Without a server: `begin_statement` for no options, each isolation level, each access mode, both together, and a value outside each enum. Live: `SHOW transaction_isolation` and `SHOW transaction_read_only` for a session, a database and a pool; Review Focus 1 on a pool of one connection; Review Focus 2 through a session; Review Focus 3 with write skew between two sessions; Review Focus 4 on table `atlas_phase2_txoptions`.
- [ ] **Step 2: Run `$BUILD`.** Expected: FAIL.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run `$BUILD && ctest --preset dev`.** Expected: all pass.
- [ ] **Step 5: Commit** `feat: choose isolation and access mode for a transaction`

### Task 3: Documentation and full verification

- [ ] **Step 1: Update `README.md`** ("Transactions": the options, the retry pattern for `serialization_failure`, `read_only_transaction`) and the project guide (one line).
- [ ] **Step 2: Run the suite under the `asan` preset.** Expected: exit 0 and no `runtime error`.
- [ ] **Step 3: Reproduce the macOS CI job** in `build/ci15` with Homebrew Clang, Release, deployment target 15.0. Expected: all pass.
- [ ] **Step 4: Compile the new header and test with GCC.** Expected: no warnings.
- [ ] **Step 5: Commit** `docs: describe transaction options`, drop the test database and delete the build directories this plan created.
