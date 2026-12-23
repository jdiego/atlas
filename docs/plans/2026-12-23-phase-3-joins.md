# Joins Implementation Plan (Phase 3, Step 2)

**Goal:** A session runs inner and left joins, returning columns, totals and whole entities of several tables.

**Architecture:** The builder already renders `JOIN` clauses, so the work is in what surrounds them. A new header, `query/sources.hpp`, knows a query's sources: it checks at compile time that the query names nothing else, and gives each source its own alias at render time. The row type then depends on which sources come from a left join, and `entity_select` gains `from`, `inner_join` and `left_join`.

**Tech Stack:** C++26, Boost.Asio coroutines, libpq 18, boost.ut 2.3.1, CMake/CTest.

**Spec:** `docs/specs/SPEC-0006-phase-3-joins-projections-aggregates.md`, delivery step 2. **Issue:** jdiego/atlas#40, which is canonical for scope and acceptance. Grouping and views belong to jdiego/atlas#41 and jdiego/atlas#42.

## Decisions recorded in the spec

Planning raised three questions that SPEC-0006 did not settle. They were decided on 2026-12-23, and the spec now holds the answers:

1. **`.from<Entity>()` is accepted on a query whose columns already name their entity,** and replaces it (Task 4).
2. **`select<E1, E2, …>()` accepts `table_instance`,** so a self-join can return both rows whole (Task 4).
3. **An `ON` predicate that names an entity joined later does not compile** (Task 1).

The spec also now says that a source without `Tag::alias` gives way to one that has it, and that aliases are compared ignoring case. Both follow from the alias rules it already had: PostgreSQL 18 rejects `FROM a u JOIN b U`.

## Decisions this plan makes

1. **The checks run when a query is rendered,** in `select_query_impl::render`, so they cover the builder and the session alike, and `where()` may still come before the join it refers to.
2. **Aliases travel in `serialize_context`.** `serialize_column_ref` looks its source up there and falls back to today's alias, so a fragment rendered without a query, and `UPDATE` and `DELETE`, do not change.
3. **`from()` is available only while the FROM entity is inferred,** which `entity_select` records in its type. Any other call fixes it.

## Global Constraints

- "A source keeps its current alias when no other source in the query has it, so the SQL of every query that works today is unchanged."
- "The same calls work on a `session` and on a `session_transaction`."
- "`all()`, `first()` and `one()` keep their Phase 2 meaning for every shape".
- Fallible operations return `std::expected<T, pg::error>`; nothing throws. New public functions are `[[nodiscard]]`. `libpq-fe.h` stays out of `include/`.
- The code must build with GCC 16, Clang 21 and Apple Clang 21, and with Boost 1.83.
- Do not run `make fix-format`, `make test` or `clang-format -i` on whole files.

Commands used below, from the repository root:

```bash
export PKG_CONFIG_PATH=/opt/homebrew/opt/postgresql@18/lib/postgresql/pkgconfig
export CPM_SOURCE_CACHE=~/.cache/cpm
export ATLAS_TEST_CONNINFO="host=localhost dbname=test_atlas_p3_joins"
/opt/homebrew/opt/postgresql@18/bin/createdb -h localhost test_atlas_p3_joins   # once; dropdb at the end
cmake --preset dev                                                              # once, and after adding a test file
BUILD="cmake --build --preset dev --target atlas_test_suite -j 4"
SUITE=./build/dev/bin/atlas_test_suite
INVALID="ctest --preset dev -R atlas_rejects_invalid_queries --output-on-failure"
```

## Review Focus

1. A parameter in an `ON` condition compared with a column that is not returned, after that column changed type. A kept statement would silently find nothing. Expected: the row is found. (Tasks 2 and 5)
2. A left-joined entity whose row is missing, next to one whose row exists but holds NULLs. With a primary key only the key decides; without one, all columns do. (Tasks 3 and 5)
3. An entity after another in the same row. Each must read its own columns, whatever their number. (Tasks 3 and 5)
4. A tag that is never joined, such as `col<mgr>(...)` with only the untagged table in FROM. It passed the Phase 2 check, which looks at the entity alone, and PostgreSQL rejected it. Expected: it does not compile. (Task 1)
5. A generated alias meeting a `Tag::alias` such as `u2`. Expected: the generated one moves on to `u3`. (Task 1)

## Files

| File | Responsibility |
| --- | --- |
| `include/atlas/query/sources.hpp` (new) | A query's sources, the checks on what it names, and the aliases |
| `include/atlas/query/sql_serialize.hpp` | `serialize_context` carries the aliases; columns use them |
| `include/atlas/query/select.hpp` | `render` runs the checks and writes the aliases |
| `include/atlas/query/projection.hpp` | Left-joined result types; `ON` parameters in the cache rule |
| `include/atlas/postgres/codec.hpp` | `decode_row` from a column offset; `decode_optional_row` |
| `include/atlas/runtime/select.hpp` | `from`, `inner_join`, `left_join`; reads entities inside a row |
| `include/atlas/runtime/session.hpp` | `select<E1, E2, …>()` on both handles |
| `include/atlas/schema/mapping.hpp` | `mapped_source`: a mapped entity or an instance of one |
| `test/src/query/test_sources.cpp` (new) | Aliases, without a server |
| `test/src/runtime/test_joins.cpp` (new) | SQL, row types and PostgreSQL behaviour of joins |
| `test/cmake/invalid-query/execute.cpp`, `check_invalid_queries.cmake` | Queries that must not compile |

---

### Task 1: Sources and aliases

**Interfaces:**
- Produces, in `atlas::detail`:
  - `query_sources_t<Query>`: `std::tuple` of the FROM source and each joined source, in that order.
  - `left_joined_sources_t<Query>`: the ones a `left_join` brought in.
  - `names_only_v<Node, Sources>`: whether a predicate, expression or order clause names only `Sources`.
  - `template <typename Query> consteval void check_sources()`: the assertions below.
  - `assign_aliases<Sources>(db)`: the alias of each source.
- `serialize_context` gains `aliases`, and `order_by_clause` gains `source_type`.

- [ ] **Step 1: Write the failing alias tests** in `test/src/query/test_sources.cpp`, suite `"query/sources"`, with tables `users`, `user_roles`, `uploads` and `posts`:

| FROM and joins | Aliases |
| --- | --- |
| `users`, `posts` | `u`, `p` |
| `users`, `user_roles` | `u`, `u2` |
| `users`, `user_roles`, `uploads` | `u`, `u2`, `u3` |
| `users`, `user_roles` tagged `alias = "u2"`, `uploads` | `u`, `u2`, `u3` |
| `users`, `posts` tagged `alias = "u"` | `u2`, `u` |
| `users`, `posts` tagged `alias = "U"` | `u2`, `U` |
| `users`, `users` with a tag that has no alias | `u`, `u2` |

  Each checks the whole SQL, with a column of every source in the SELECT list, `ON`, `WHERE` and `ORDER BY`, and an aggregate.

- [ ] **Step 2: Add the failing compile cases** to `execute.cpp`, using `atlas::select(...)...to_command(schema)` where the session has no `inner_join` yet:

| Case | Message |
| --- | --- |
| `unjoined_tag` | `names an entity that is not among its sources` |
| `order_by_another_entity` | the same |
| `on_names_a_later_join` | `an ON predicate names an entity that is not joined yet` |
| `same_source_twice` | `the same entity is a source twice` |
| `same_tag_alias` | `two sources of a query have the same Tag::alias` |

- [ ] **Step 3: Run them to see them fail,** then implement, then run `${=BUILD} && $SUITE` and `${=INVALID}`. Every existing SQL test must pass unchanged.
- [ ] **Step 4: Commit** `feat: give the sources of a query distinct aliases`.

---

### Task 2: Row types and the cache rule

**Interfaces:**
- `row_type_t<Selected, LeftJoined = std::tuple<>>`: a column or entity of a source in `LeftJoined` becomes optional, once.
- `expression_result` accepts `all_columns_t`.
- `returns_compared_columns(query)` covers every `ON` predicate and `where()`.

- [ ] **Step 1: Write the failing tests** in `test_projection.cpp`:

| `atlas::select(...)` with `Other` left-joined | Row |
| --- | --- |
| `&Score::id, &Other::id` | `tuple<int64_t, optional<int64_t>>` |
| `&Other::note` (already optional) | `optional<string>` |
| `all<Score>(), all<Other>()` | `tuple<Score, optional<Other>>` |
| `count(&Other::id), max(&Other::id)` | `tuple<int64_t, optional<int64_t>>` |
| `col<rival>(&Score::id), &Score::id`, with only `rival` left-joined | `tuple<optional<int64_t>, int64_t>` |

| Selected, joining `Other` | `ON` | Reusable |
| --- | --- | --- |
| `&Score::name` | `col(&Other::id) == col(&Score::id)` | true |
| `&Score::name` | `… && col(&Other::id) > 3` | **false** |
| `&Score::name, &Other::id` | `… && col(&Other::id) > 3` | true |
| `&Score::name, &Other::id` | the same, and `where(col(&Score::level) == 1)` | **false** |
| `all<Other>()` | the first of two joins has a parameter on `Score` | **false** |

- [ ] **Step 2: Run, implement, run, commit** `feat: type the results of a left join`.

---

### Task 3: Reading an entity inside a row

**Interfaces:**
- `decode_row(result, row, table, std::size_t first_column = 0)`.
- `decode_optional_row(result, row, table, first_column = 0) -> std::expected<std::optional<Entity>, pg::error>`.

- [ ] **Step 1: Write the failing tests** in `test_decode_row.cpp`: a row read from column 2; a NULL key gives an empty optional though other columns hold values; a present key with a NULL in a required column is a `decoding_failure`; without a key, all NULL is empty and one value is not; a missing cell is an error, not an empty optional.
- [ ] **Step 2: Run, implement, run, commit** `feat: decode an entity from a column offset`.

---

### Task 4: Joins on sessions

**Interfaces:**
- `entity_select` gains `from<Source>()`, `inner_join<Source>(on)` and `left_join<Source>(on)`; `order_by` takes a column of any source; terminals return `row_type_t<Selected, left_joined_sources_t<Query>>`.
- `select_without_from` rejects `inner_join` and `left_join` with its existing message.
- Both handles: `template<mapped_source First, mapped_source... Rest> [[nodiscard]] auto select();`

- [ ] **Step 1: Write the failing tests without a server** in `test_joins.cpp`: the SQL of the spec's two examples that need no view, `from` replacing the inferred entity, `where` before `join`, a self-join through `select<Employee, manager>()`, the terminal types on both handles, and the cache decision passed to the owner.
- [ ] **Step 2: Add the failing compile cases,** and a join of each kind to `valid`. `entity_in_a_list` now compiles, so it moves to `valid`:

| Case | Query | Message |
| --- | --- | --- |
| `unjoined_entity` | `select<User, Post>().all()` | `names an entity that is not among its sources` |
| `from_without_selected_entity` | `select(&User::id).from<Post>().all()` | the same |
| `join_without_from` | `select(&User::id, &Post::id).inner_join<Post>(…)` | `name the FROM entity with .from<Entity>()` |
| `from_after_join` | `select(&User::id).inner_join<Post>(…).from<User>()` | `from<>() must directly follow select(expressions...)` |
| `from_after_entities` | `select<User>().from<Post>()` | the same |
| `join_on_an_aggregate` | `….inner_join<Post>(count())` | `is_predicate` |
| `unsupported_expression` | `select(5).from<User>().all()` | `select() accepts columns, aggregates, or all<Entity>()` |

- [ ] **Step 3: Run, implement, run, commit** `feat: run joins from a session`.

---

### Task 5: PostgreSQL behaviour and documentation

- [ ] **Step 1: Write the PostgreSQL tests,** suite `"runtime/joins/integration"`. They confirm the finished path; if one fails, fix the code before going on.

| Test | Assertions |
| --- | --- |
| `"joined columns and entities come back"` | On both handles: tuples of columns, `select<Post, User>()`, and `all<User>()` between columns, for zero, one and several rows, through `all`, `first` and `one` |
| `"tables that share an initial can be joined"` | Real tables `atlas_phase3_authors` and `atlas_phase3_articles` |
| `"a left join keeps rows without a match"` | Optional column, already optional column, and entity with a key |
| `"an entity without a key is missing when all its columns are NULL"` | A match, no match, and a match whose columns are all NULL |
| `"a table joins itself"` | `select<Employee, manager>()` with `left_join` |
| `"totals cover the joined rows"` | `count()`, `count(column)` and `max` over a left join |
| `"an ON parameter follows a column that changes type"` | One connection; as step 1's filter test, with the parameter in `ON` |
| `"one undecodable joined value fails the whole read"` | `errc::decoding_failure` |

- [ ] **Step 2: Check that the cache test can fail:** force `statement_reuse::cached`, see it fail, and undo the change.
- [ ] **Step 3: Update the README:** a subsection `### Joining tables`, the result table, "Prepared statements", and the lines that limit sessions to one entity.
- [ ] **Step 4: Check the headers with GCC 16,** then run everything once with `cmake --build --preset dev -j 4 && ctest --preset dev --output-on-failure`.
- [ ] **Step 5: Commit** `docs: describe joins`, and drop the test database.
