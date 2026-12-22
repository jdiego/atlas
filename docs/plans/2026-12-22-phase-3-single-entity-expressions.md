# Single-Entity Expressions Implementation Plan (Phase 3, Step 1)

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** A session can select columns and aggregates of one entity, returning a plain value for one expression and a `std::tuple` for several.

**Architecture:** The builder already renders this SQL, so nothing changes there. A new header gives every expression its result type and decides whether a query may use the statement cache. `entity_select` then decodes the row type its query selects instead of always decoding `Entity`, and sessions gain a `select(e...)` overload that finds the FROM entity in the expressions.

**Tech Stack:** C++26, Boost.Asio coroutines, libpq 18, boost.ut 2.3.1, CMake/CTest.

**Spec:** `docs/specs/SPEC-0006-phase-3-joins-projections-aggregates.md`, delivery step 1. Joins, `select<E1, E2, …>()`, grouping and views belong to later plans.

## Open questions on the spec

SPEC-0006 does not settle these three. The tasks below are written for the proposed answers; **do not start until the user has confirmed them**, and change the tasks named if an answer differs.

1. **Proposed: a minimal `.from<Entity>()` moves from step 2 to step 1** (Task 3). `count()` names no entity, so `db.select(atlas::count())` cannot know its table, yet the spec puts whole-table totals in this step. A query whose expressions do not name exactly one source offers only `.from<Entity>()`, and any other call on it fails to compile with a message that says so. Step 2 extends it with joins. Task 3 amends the spec's delivery list. The alternative is to leave `count()` on its own to step 2 and offer only `count(column)` now.
2. **Proposed: `min` and `max` of a nullable column are `std::optional<T>`, not a nested optional** (Task 1). Both "no rows" and "only NULLs" are NULL in PostgreSQL.
3. **Proposed: an aggregate over a column does not count as returning that column** for the cache rule (Task 2). `SUM(smallint)` and `SUM(integer)` are both `bigint`, so the result would not reveal that the column changed type.
## Decisions this plan makes

1. **The aggregate-with-column check runs in `all()`, `first()` and `one()`,** not in `select(...)`, so that step 3 can add `group_by()` between them.
2. **`all<Entity>()` works only as the single expression.** In a list it needs `decode_row` from an offset, which is step 2.

## Global Constraints

- "`select(e)` with one expression" returns "the expression's type, not a one-element tuple".
- "`all()`, `first()` and `one()` keep their Phase 2 meaning for every shape".
- "The same calls work on a `session` and on a `session_transaction`."
- "`select<Entity>()` and the builder's existing calls keep their SQL and results".
- Fallible operations return `std::expected<T, pg::error>`; nothing throws. New public functions are `[[nodiscard]]`. `libpq-fe.h` stays out of `include/`.
- The code must build with GCC 16, Clang 21 and Apple Clang 21, and with Boost 1.83.
- Do not run `make fix-format`, `make test` or `clang-format -i` on whole files.
- Commit messages and the PR carry no mention of AI tools.

Commands used below, from the repository root:

```bash
export PKG_CONFIG_PATH=/opt/homebrew/opt/postgresql@18/lib/postgresql/pkgconfig
export CPM_SOURCE_CACHE=~/.cache/cpm
export ATLAS_TEST_CONNINFO="host=localhost dbname=test_atlas_p3"
/opt/homebrew/opt/postgresql@18/bin/createdb -h localhost test_atlas_p3   # once; dropdb at the end
cmake --preset dev                                                        # once, and after adding a test file
BUILD="cmake --build --preset dev --target atlas_test_suite -j 4"
SUITE=./build/dev/bin/atlas_test_suite
```

## Review Focus

1. A filter on a column that is not returned, after that column changed type. A cached statement keeps the old parameter type and silently finds nothing: checked on PostgreSQL 18 with `real` changed to `double precision`. Expected: the row is found. (Task 3)
2. `first()` on a nullable column. "No row" and "a row holding NULL" must stay distinct: `std::optional<std::optional<T>>`. (Task 3)
3. One undecodable value in the middle of a tuple query's rows. Expected: `errc::decoding_failure`, never a partial vector. (Task 3)
4. `all()` on a single `bool` column, which fills a `std::vector<bool>` with its proxy elements. Expected: it compiles and keeps the values. (Task 3)
5. An unmapped member selected alone or inside an aggregate. Expected: `errc::mapping_failure`, and the session stays usable. (Task 3)

## Files

| File | Responsibility |
| --- | --- |
| `include/atlas/query/projection.hpp` (new) | Result type, source and row type of select expressions; the cache rule |
| `include/atlas/query/aggregate.hpp` | `sum` and `avg` reject non-numeric columns |
| `include/atlas/runtime/statement_reuse.hpp` (new) | `detail::statement_reuse`, moved unchanged out of `targeted.hpp` |
| `include/atlas/runtime/select.hpp` | Decodes any row type; `select_without_from` |
| `include/atlas/runtime/session.hpp` | `select(e...)` on both handles |
| `test/src/query/test_projection.cpp` (new) | Types and cache rule, no server |
| `test/src/runtime/test_projection.cpp` (new) | SQL, terminals and PostgreSQL behaviour |
| `test/cmake/invalid-query/execute.cpp`, `check_invalid_queries.cmake` | Queries that must not compile |

---

### Task 1: Result types of expressions

**Files:**
- Create: `include/atlas/query/projection.hpp`, `test/src/query/test_projection.cpp`
- Modify: `include/atlas/query/aggregate.hpp`, `include/atlas/atlas.hpp`
- Modify: `test/cmake/invalid-query/query.cpp`, `test/cmake/check_invalid_queries.cmake`

**Interfaces:**
- Consumes: `column_ref`, the aggregate nodes, `all_columns_t<Source>`, `detail::comparison_type_t<T>` (removes `std::optional`), `range_checkable_integer`.
- Produces, in `atlas::detail`:
  - `expression_result_t<Expr>`: the C++ type of one expression.
  - `row_type_t<Selected>`: for a `std::tuple` of expressions, the type of a row.
  - `sole_source_t<Selected>`: the one source every expression names, or `void` when they name none or several. `count_star_expr` names none and is ignored when another expression names one. The source keeps its tag.
  - `inline constexpr bool mixes_aggregates_v<Selected>`: true when an aggregate is selected with anything that is not one.
  - `template <typename Column> concept numeric_column`: an integer that is neither `bool` nor a character, `float` or `double`, ignoring `std::optional`.

- [ ] **Step 1: Write the failing tests** in `test/src/query/test_projection.cpp`, suite `"query/projection"`, in namespace `projection_fixture`:

```cpp
struct Score {
    std::int64_t id{};
    std::string name{};
    std::int16_t level{};
    float ratio{};
    double weight{};
    bool active{};
    std::optional<std::int32_t> rank{};
};
struct Other { std::int64_t id{}; };
```

`"each expression has its result type"`, where `result<E>` abbreviates `expression_result_t<select_expr_t<E>>`:

| Expression | Expected |
| --- | --- |
| `&Score::name` / `atlas::col(&Score::rank)` | `std::string` / `std::optional<std::int32_t>` |
| `count()` / `count(&Score::rank)` | `std::int64_t` |
| `min(&Score::name)` / `max(&Score::level)` | `std::optional<std::string>` / `std::optional<std::int16_t>` |
| `min(&Score::rank)` | `std::optional<std::int32_t>` |
| `sum(&Score::level)` / `sum(&Score::rank)` | `std::optional<std::int64_t>` |
| `sum(&Score::ratio)` / `sum(&Score::weight)` | `std::optional<float>` / `std::optional<double>` |
| `avg(&Score::level)` / `avg(&Score::ratio)` / `avg(&Score::rank)` | `std::optional<double>` |

`"one expression is a value and several are a tuple"`, `"the source comes from the expressions"` and `"an aggregate does not mix with a column"`, on `decltype(query.selected)`:

| `atlas::select(...)` | `row_type_t` | `sole_source_t` | `mixes_aggregates_v` |
| --- | --- | --- | --- |
| `&Score::name` | `std::string` | `Score` | false |
| `&Score::name, &Score::id` | `std::tuple<std::string, std::int64_t>` | `Score` | false |
| `count()` | `std::int64_t` | `void` | false |
| `count(), max(&Score::id)` | `std::tuple<std::int64_t, std::optional<std::int64_t>>` | `Score` | false |
| `count(), &Score::id` | `std::tuple<std::int64_t, std::int64_t>` | `Score` | true |
| `&Score::id, &Other::id` | `std::tuple<std::int64_t, std::int64_t>` | `void` | false |
| `col<tag>(&Score::id)` | `std::int64_t` | `table_instance<Score, tag>` | false |
| `all<Score>()` | `Score` | `Score` | false |

- [ ] **Step 2: Add the failing compile cases** to `query.cpp`: `sum_of_text` (`atlas::sum(&User::name)`), `average_of_flag` (`avg` of a `bool` column) and `sum_of_optional_text`, using that file's fixture and adding a member where it lacks one. Register each with the message `"sum() and avg() require a numeric column"`.

- [ ] **Step 3: Run them to see them fail**

Run: `cmake --preset dev && ${=BUILD}`
Expected: FAIL, `atlas/query/projection.hpp` not found.

- [ ] **Step 4: Implement** the traits above. `expression_result_t` of anything else, and of `all_columns_t` inside a longer list, is a `static_assert` failure: `"select() accepts columns, aggregates, or all<Entity>() on its own"`. Put `numeric_column` in `aggregate.hpp`, and assert it with the message of Step 2 in all four `sum` and `avg` factories. Add `projection.hpp` to `atlas.hpp`.

- [ ] **Step 5: Run the tests**

Run: `${=BUILD} && $SUITE && ctest --preset dev -R atlas_rejects_invalid_queries --output-on-failure`
Expected: PASS for both.

- [ ] **Step 6: Commit**

```bash
git add include/atlas test/src/query test/cmake
git commit -m "feat: give select expressions a result type"
```

---

### Task 2: The statement cache rule

**Files:**
- Create: `include/atlas/runtime/statement_reuse.hpp`
- Modify: `include/atlas/query/projection.hpp`, `include/atlas/runtime/targeted.hpp`
- Test: `test/src/query/test_projection.cpp`

**Interfaces:**
- Consumes: the predicate nodes and concepts of `predicate.hpp`, `select_query_impl::selected` and `::where_pred`.
- Produces: `template <typename Query> [[nodiscard]] auto detail::returns_compared_columns(const Query &query) -> bool`, and `detail::statement_reuse` in its own header.

- [ ] **Step 1: Write the failing test** `"a query is reusable when it returns what it compares"`. Add a member `std::int16_t grade{}` to `Score`: it shares its type with `level`, so only the member pointer tells them apart.

| Selected | `where(...)` | Expected |
| --- | --- | --- |
| `&Score::name` | none | true |
| `&Score::name` | none, with `limit(1).offset(2)` | true |
| `&Score::level` | `col(&Score::level) == 1` | true |
| `&Score::grade` | `col(&Score::level) == 1` | **false** |
| `&Score::level, &Score::grade` | `col(&Score::level) == 1 && col(&Score::grade) == 2` | true |
| `&Score::level` | `col(&Score::level) == 1 \|\| !(col(&Score::name) == "x")` | false |
| `&Score::name` | `col(&Score::level).in({1, 2})` | false |
| `&Score::id` | `col(&Score::name).like("a%")` | false |
| `&Score::name` | `col(&Score::rank).is_null()` | true |
| `&Score::name` | `col(&Score::level) == col(&Score::grade)` | true |
| `count()` | `col(&Score::level) == 1` | false |
| `max(&Score::level)` | `col(&Score::level) == 1` | false |
| `all<Score>()` | `col(&Score::level) == 1` | true |

- [ ] **Step 2: Run it to see it fail**

Run: `${=BUILD}`
Expected: FAIL, `returns_compared_columns` is not declared.

- [ ] **Step 3: Implement it.** Walk the predicate as `detail::walk_predicate` does. A comparison with a literal, and every `in`, needs its column among the results: a selected `column_ref` with the same `source_type`, the same value type and an equal `ptr`, or `all_columns_t` of the same source. Null checks and column-to-column comparisons send no parameter. Move `statement_reuse` with its comment, and include it from `targeted.hpp`.

- [ ] **Step 4: Run the tests**

Run: `${=BUILD} && $SUITE`
Expected: PASS.

- [ ] **Step 5: Commit**

```bash
git add include/atlas test/src/query
git commit -m "feat: decide statement reuse from the selected columns"
```

---

### Task 3: `select(e...)` on sessions

**Files:**
- Modify: `include/atlas/runtime/select.hpp`, `include/atlas/runtime/session.hpp`
- Modify: `test/src/runtime/test_select.cpp` (`recording_owner::run` takes the reuse argument)
- Modify: `test/cmake/invalid-query/execute.cpp`, `test/cmake/check_invalid_queries.cmake`
- Modify: `README.md`, `docs/specs/SPEC-0006-phase-3-joins-projections-aggregates.md`
- Test: `test/src/runtime/test_projection.cpp`

**Interfaces:**
- Consumes: everything Tasks 1 and 2 produce, and `Owner::run(std::expected<sql_command, pg::error>, detail::statement_reuse)`.
- Produces, on `session` and `session_transaction`:

```cpp
template<typename... Expressions>
    requires(sizeof...(Expressions) > 0)
[[nodiscard]] auto select(Expressions &&...expressions);
```

- It returns `entity_select<Entity, Owner, Query>` when `sole_source_t` is not `void`, with the FROM source already set, and `select_without_from<Owner, Query>` otherwise.
- `select_without_from::from<Source>() &&` returns the `entity_select`. Its `where`, `all`, `first` and `one` only hold a `static_assert`: `"this query does not name exactly one entity: name the FROM entity with .from<Entity>()"`.
- `entity_select` keeps its template parameters. Its terminals return `Row = detail::row_type_t<decltype(Query::selected)>` in place of `Entity`, so `select<Entity>()` is unchanged.
- `read_all`, `read_first` and `read_one` take `<Selected>` and share `template<typename Selected> [[nodiscard]] auto detail::read_row(const pg::result &, std::size_t row) -> std::expected<row_type_t<Selected>, pg::error>`: `decode_row` for `all_columns_t`, otherwise `decode_value` for each expression by position, returning the first failure.

- [ ] **Step 1: Write the failing tests without a server** in `test/src/runtime/test_projection.cpp`. Reuse the `recording_owner` idea of `test_select.cpp`, also recording the `statement_reuse`. The entity `Score` has `std::int64_t id` (generated primary key), `std::string name`, `std::int16_t level`, `std::int64_t points`, `double weight`, `bool active`, `std::optional<std::int32_t> rank`, and an unmapped `std::int32_t cached`. Its table is `atlas_phase3_scores`, so its alias is `a`.

  - `"terminals return the selected shape"`: `static_assert`s on both handles that `select(&Score::name)` gives `pg_awaitable` of `std::vector<std::string>`, `std::optional<std::string>` and `std::string` for `all`, `first` and `one`; the tuple forms for `select(&Score::name, &Score::id)`; and that `select(&Score::rank).first()` gives `std::optional<std::optional<std::int32_t>>`.
  - `"expressions render in the order they are given"`:
    - `select(&Score::name, &Score::id).where(col(&Score::id) > 3).order_by(&Score::name).limit(2).all()` renders `SELECT a."name", a."id" FROM "atlas_phase3_scores" a WHERE a."id" > $1 ORDER BY a."name" ASC LIMIT $2` with `{"3", "2"}`.
    - `select(atlas::count()).from<Score>().one()` renders `SELECT COUNT(*) FROM "atlas_phase3_scores" a LIMIT $1` with `{"2"}`.
  - `"a filter on a column that is not returned is not prepared"`: `select(&Score::name).where(col(&Score::level) == 1)` runs with `never`; `select(&Score::level)` with the same filter, and `select<Score>()`, run with `cached`.

- [ ] **Step 2: Add the failing compile cases** to `execute.cpp`, and the queries of Step 1 to its `valid` case:

| Case | Query | Message |
| --- | --- | --- |
| `count_without_from` | `db.select(atlas::count()).all()` | `name the FROM entity with .from<Entity>()` |
| `several_entities_without_from` | `db.select(&User::id, &Post::id).all()` | `name the FROM entity with .from<Entity>()` |
| `aggregate_with_column` | `db.select(&User::name, atlas::count()).all()` | `cannot select both an aggregate and a plain column` |
| `aggregate_in_where` | `db.select(&User::id).where(atlas::count(&User::id)).all()` | `is_predicate` |
| `expression_of_another_entity` | `db.select(&User::id, &Post::id).from<User>().all()` | `Entity is not registered in this storage` |

- [ ] **Step 3: Run them to see them fail**

Run: `cmake --preset dev && ${=BUILD}`
Expected: FAIL, no matching `select`.

- [ ] **Step 4: Implement** the interfaces above. `run()` passes `statement_reuse::cached` when `returns_compared_columns(query_)` holds and `never` otherwise. The terminals assert `!mixes_aggregates_v`. Both handles call one free function in `detail`, a friend of `entity_select`, instead of repeating the choice of return type.

- [ ] **Step 5: Run the tests**

Run: `${=BUILD} && $SUITE && ctest --preset dev -R atlas_rejects_invalid_queries --output-on-failure`
Expected: PASS for both. The Phase 2 select tests pass with no change except `recording_owner::run`.

- [ ] **Step 6: Write the PostgreSQL tests**, suite `"runtime/projection/integration"`, skipped without a server as in `test_select.cpp`. The fixture recreates the table for each test. These confirm the finished path, so they should pass at once; if one fails, fix the code before going on.

| Test | Assertions |
| --- | --- |
| `"columns come back as values and tuples"` | On a session, then in a transaction: `all()` with zero, one and three matches; `first()` empty and filled; `one()` returns the value, `errc::not_found` and `errc::multiple_rows` |
| `"totals cover the filtered rows"` | On both handles: `count()`, `count(&Score::rank)` skipping NULLs, `min`, `max`, `sum`, and `avg` of levels 1 and 2 equal to `1.5`, together in one tuple |
| `"totals over no rows are empty"` | `count()` is `0`; `min`, `max`, `sum` and `avg` are `std::nullopt` |
| `"a sum beyond int64 is a decoding failure"` | Two rows with `points` of `9223372036854775807`: `sum(&Score::points)` gives `errc::decoding_failure`, and `max` still returns the value |
| `"a filter follows a column that changes type"` | Pool of one connection, `weight` first altered to `real`. `select(&Score::id).where(col(&Score::weight) == 0.1).one()` finds the row. After `ALTER … TYPE double precision` and setting the value to `0.1` again, the same call finds it again |
| `"a missing row is not a NULL value"` | `select(&Score::rank).first()`: the outer optional is empty with no match, and holds an empty inner optional for a NULL rank |
| `"one undecodable value fails the whole read"` | A second mapping reads the text column as an integer, as `NumberedPerson` does: a tuple query over `"1"`, `"oops"`, `"3"` gives `errc::decoding_failure` |
| `"a bool column fills a vector"` | `select(&Score::active).order_by(&Score::id).all()` equals `std::vector<bool>{true, false, true}` |
| `"an unmapped member leaves the session usable"` | Selecting it alone and inside `max` gives `errc::mapping_failure`; the next query succeeds |

- [ ] **Step 7: Update the documents**
  - `README.md`, "Queries": a subsection `### Selecting columns and totals` with one tuple example, one `count()` with `.from<>()`, the result-type table for step 1's expressions, the no-row-or-NULL distinction, and the decoding failure on overflow. "Prepared statements": say that a query filtering on a column it does not return is not prepared, and why. Lines 5 and 376: sessions now also run projections and totals over one entity.
  - `SPEC-0006`, "Delivery": step 1 becomes "…, totals over a whole table, and `.from<>()` for a query whose expressions name no single entity"; step 2 says "`.from<>()` with joins". No metadata changes, so `docs/specs/index.md` stays as it is.

- [ ] **Step 8: Run everything once**

Run: `cmake --build --preset dev -j 4 && ctest --preset dev --output-on-failure`
Expected: `100% tests passed`, with the integration suites running rather than skipped.

- [ ] **Step 9: Commit and clean up**

```bash
git add include test README.md docs/specs
git commit -m "feat: select columns and totals of one entity"
/opt/homebrew/opt/postgresql@18/bin/dropdb -h localhost test_atlas_p3
```

## Left to later steps

- `order_by()` with a plain column on a query of totals compiles and PostgreSQL rejects it with `42803`. Step 3 maps that code to `errc::grouping_error`.
- `min()` and `max()` on a `bool` column compile, and PostgreSQL rejects them because it has no such aggregate. The spec restricts only `sum` and `avg`.
- `order_by()` on a tagged column, `ON` parameters in the cache rule, and distinct aliases come with joins in step 2.
