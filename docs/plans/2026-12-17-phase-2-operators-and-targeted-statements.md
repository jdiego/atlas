# Operators and Targeted Statements Implementation Plan (Phase 2, PR 2)

**Goal:** Checked comparisons with operator syntax, and `update<Entity>()` / `remove<Entity>()` on sessions and transactions.

**Architecture:** One new header holds the comparison rules: which right-hand sides compile, and how they are stored. Named functions, operators, `in()` and `set()` all go through it. Two thin runtime classes bind the existing UPDATE and DELETE builders to a session, as `entity_select` does for SELECT.

**Tech Stack:** C++23, Boost.Asio coroutines, libpq 18, boost.ut 2.3.1, CMake/CTest.

**Spec:** `docs/specs/2026-12-15-phase-2-typed-queries-design.md`, delivery step 2. Transaction options and the statement cache belong to later plans. The branch `feat/phase-2-operators` starts from `main` after PR #8 was merged.

## Global Constraints

- `postgres_codec<T>` is the only way a value reaches SQL.
- Nothing in the query layer throws; fallible calls return `std::expected<T, pg::error>`.
- New public functions are `[[nodiscard]]`. No libpq types in public headers.
- The code must build with GCC 14, and with Clang 23 targeting macOS 15.
- Do not run `make fix-format`; format only files this plan creates.

Commands, from the repository root:

```bash
export PKG_CONFIG_PATH=/opt/homebrew/opt/postgresql@18/lib/postgresql/pkgconfig
export ATLAS_TEST_CONNINFO="host=localhost port=5432 user=<user> dbname=test_atlas_p2_operators"
BUILD="cmake --build --preset dev -j 5"
SUITE=./build/dev/bin/atlas_test_suite
```

## Review Focus

1. Two columns compared in a program that includes `atlas/atlas.hpp`. Expected: compiles. The schema's `detail::column_ref` may shadow the query's. (Task 1)
2. A `double` too large for a `float` column. Expected: `invalid_argument`, not a silent comparison with infinity. (Task 1)
3. A targeted statement whose value cannot be rendered. Expected: no row changes and the session stays usable. (Task 4)
4. An `execute()` awaitable stored and awaited after the builder is gone. Expected: it works, also under ASan. (Task 4)
5. `remove` filtered by `in()` with an empty list. Expected: removes nothing. (Task 4)

---

### Task 1: Comparison rules

**Files:**
- Create: `include/atlas/query/comparison.hpp`, `test/src/query/test_comparison.cpp`
- Modify: `include/atlas/query/expr.hpp`, `predicate.hpp`, `sql_serialize.hpp`, `include/atlas/schema/table.hpp`, `test/cmake/check_invalid_queries.cmake`, `test/cmake/invalid-query/query.cpp`

**Interfaces, in `namespace atlas::detail`:**

```cpp
template<typename T> using comparison_type_t;           // T without std::optional
template<typename V, typename Column> concept comparable_with;   // value rules, as a yes/no answer
template<typename Column, typename V> constexpr auto make_operand(V &&value);
    // member pointer or column_ref -> column_ref; anything else -> literal<stored type>
template<typename Expr-template, typename E, typename T, typename Tag, typename V>
constexpr auto compare(column_ref<E, T, Tag>, V &&);    // behind eq, ne, lt, lte, gt, gte
// On serialize_context:
template<typename Column, typename T> auto bind_as(const T &value) -> std::string;
```

Decisions:
- An integer keeps its own type in the literal when it differs from the column's, and a wider floating-point value does too. `bind_as` converts it when rendering, and records `invalid_argument` when it does not fit. Every other value is converted to the column's type when the node is built.
- `std::string_view` is accepted for `std::string` columns, as today, although the conversion is explicit.
- An arithmetic column accepts other convertible values only without narrowing, the rule `normalize_key` uses.
- A text column is `std::string`, or a type whose `pg_type` has the `TEXT` OID. `like()` takes a `std::string` pattern.
- `in()` stays constrained rather than asserted, so `requires` can probe it; its elements follow `comparable_with`.
- `rhs_operand` and `make_rhs` in `expr.hpp` go away.

Messages, which the compile-rejection cases check:

| Case | Message |
| --- | --- |
| `eq(&User::age, 3.7)` | `an integer column cannot be compared with a floating-point value` |
| `eq(&User::age, true)`, `eq(&User::active, 1)`, `eq(&User::active, "t")` | `bool can only be compared with bool` |
| `eq(&User::email, std::nullopt)` and an optional value | `use is_null() or is_not_null()` |
| `eq(&User::age, &User::id)` (`int32` and `int64`) | `columns of different types cannot be compared` |
| `eq(&User::name, 5)` | `the value does not convert to the column's type` |
| `like(&User::age, "1%")` | `like() requires a text column` |

- [ ] **Step 1: Write failing tests** in `test_comparison.cpp`, which includes only `atlas/atlas.hpp`: text literal and `string_view` against `std::string` and `std::optional<std::string>` columns; `int` against `int16_t`, `int64_t`, `double` and `float` columns; `uint64_t` max against `int64_t` and `70000` against `int16_t` give `invalid_argument`, also inside `in()`; `1e300` against `float` gives `invalid_argument`, while `0.1` binds `"0.1"`; infinity still binds; two columns, one nullable, compare; `like` on a domain type mapped to `TEXT`. Add the cases above to `query.cpp`.
- [ ] **Step 2: Run `$BUILD`** and the `atlas_rejects_invalid_queries` test. Expected: both FAIL.
- [ ] **Step 3: Implement.** Rename the schema's `detail::column_ref` to `detail::table_column` if Review Focus 1 reproduces.
- [ ] **Step 4: Run `$BUILD && $SUITE && ctest --preset dev -R invalid`.** Expected: exit 0.
- [ ] **Step 5: Commit** `feat: check query comparisons against the column type`

### Task 2: Operators

**Files:** Modify `expr.hpp`, `predicate.hpp`, `select.hpp`, `runtime/select.hpp`; create `test/src/query/test_operators.cpp`; extend the compile cases.

**Interfaces:** on `column_ref`: `is_null()`, `is_not_null()`, `like(V)`, `in(Range)`, `in(std::initializer_list<V>)`, `asc()`, `desc()`. In `namespace atlas`: `== != < <= > >=` with a `column_ref` on the left, and `&& || !` on predicates. `asc()`/`desc()` return `detail::order_by_clause`, which moves to `expr.hpp`. `select_query_impl::order_by` and `entity_select::order_by` accept that clause, and `entity_select` also accepts an untagged `column_ref`.

- [ ] **Step 1: Write failing tests:** each operator and member builds the same type and SQL as its named function; `a == 1 && b == 2 || !(c == 3)` renders `((a AND b) OR NOT (c))`; `order_by(col(..).desc())` renders `DESC`. Compile case `42 == col(&User::age)` is rejected.
- [ ] **Step 2: Run `$BUILD`.** Expected: FAIL.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run `$BUILD && $SUITE && ctest --preset dev -R invalid`.** Expected: exit 0.
- [ ] **Step 5: Commit** `feat: write predicates with operators`

### Task 3: Checked `set()` on updates

**Files:** Modify `include/atlas/query/update.hpp`, `comparison.hpp`; test in `test_comparison.cpp` and the compile cases.

**Interfaces:** `template<typename T, typename V = T> auto update_query_impl::set(T Entity::*, V &&) &&`, storing `detail::make_assignment<T>(value)`.

Decisions:
- Same rules as comparisons. A nullable column also takes `std::nullopt` and an optional whose value type is accepted; a non-nullable one rejects both with `the column is not nullable`.
- Another column of the same entity is accepted, so `SET a = b` works.
- A generated column records `invalid_argument` while rendering, with the column name in the message.

- [ ] **Step 1: Write failing tests:** `set(&Order::note, "x")`, `std::nullopt`, `std::optional<int>` into an `optional<int64_t>` column, out-of-range integers, a generated column, a column from another column. Compile cases: `nullopt` into a non-nullable column, `3.7` into an integer.
- [ ] **Step 2: Run `$BUILD`.** Expected: FAIL.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run `$BUILD && $SUITE && ctest --preset dev -R invalid`.** Expected: exit 0.
- [ ] **Step 5: Commit** `feat: check the values an update sets`

### Task 4: Targeted update and remove from a session

**Files:**
- Create: `include/atlas/runtime/targeted.hpp`, `test/src/runtime/test_targeted.cpp`, `test/cmake/invalid-query/execute.cpp`
- Modify: `pg/result.hpp`, `src/pg/result.cpp`, `runtime/session.hpp`, `atlas.hpp`, `test/CMakeLists.txt`, `test/cmake/compile_cases.cmake`, `check_invalid_queries.cmake`

**Interfaces:**

```cpp
auto pg::result::affected_rows() const noexcept -> std::uint64_t;   // 0 when the command reports none
enum class statement_scope : std::uint8_t { unset, filtered, all_rows };
class entity_update;   // set, where, all_rows, execute
class entity_remove;   // where, all_rows, execute
auto execute() && -> pg_awaitable<std::uint64_t>;
// On session and session_transaction:
template<mapped_entity Entity> auto update();
template<mapped_entity Entity> auto remove();
```

Decisions:
- `execute()` in scope `unset` fails with `execute() needs .where(...) or .all_rows()`. `where()` and `all_rows()` exclude each other at compile time.
- `execute()` renders before returning; its awaitable depends only on the session.
- The compile cases in `execute.cpp` need Boost, so the CMake test passes the suite's include directories.

- [ ] **Step 1: Write failing tests.** Live, on table `atlas_phase2_targets`, on a session and in a transaction: zero, one and several affected rows; `all_rows()`; NULL assignment; an injection payload in `set` and `where`; Review Focus 3, 4 and 5; rollback undoes both; `invalid_state` on the session while a transaction is open. `affected_rows()` is 0 for `BEGIN` and for an empty result. Compile cases: unfiltered `execute()` for both, `where` after `all_rows`, `execute()` without `set`.
- [ ] **Step 2: Run `$BUILD`.** Expected: FAIL.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run `$BUILD && ctest --preset dev`.** Expected: 7 of 7.
- [ ] **Step 5: Commit** `feat: update and remove many rows from a session`

### Task 5: Documentation and full verification

- [ ] **Step 1: Update `README.md`** ("Queries": operators, comparison rules, targeted statements, `all_rows()`; "Current boundaries") and the project guide (one line each for `comparison.hpp` and `targeted.hpp`).
- [ ] **Step 2: Run the suite under the `asan` preset.** Expected: exit 0 and no `runtime error`.
- [ ] **Step 3: Reproduce the macOS CI job** in `build/ci15` with Homebrew Clang, Release, deployment target 15.0. Expected: 7 of 7.
- [ ] **Step 4: Run the compile-rejection scripts with `g++-16`.** Expected: exit 0.
- [ ] **Step 5: Commit** `docs: describe operators and targeted statements`, drop the test database and delete the build directories this plan created.
