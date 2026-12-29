# SPEC-0005 — Phase 2 Typed Queries

**Status:** Delivered
**Date:** 2026-12-15
**Areas:** data-mapper, queries, async-runtime
**Components:** include/atlas/runtime, include/atlas/query, src/async
**Related:** SPEC-0001, SPEC-0003, SPEC-0004, SPEC-0006, SPEC-0007, SPEC-0012, SPEC-0013, SPEC-0014, SPEC-0016
**Supersedes:** None
**Tracking:** jdiego/atlas#18

---

## Objective

Let a session run typed queries, not only look rows up by primary key:

```cpp
auto users = co_await db.select<User>()
    .where(atlas::col(&User::active) == true && atlas::col(&User::email).is_not_null())
    .order_by(atlas::col(&User::name).asc())
    .limit(20)
    .all();

auto renamed = co_await db.update<User>()
    .set(&User::name, "Diego")
    .where(atlas::col(&User::id) == 42)
    .execute();
```

The same calls work on a `session` and on a `session_transaction`.

## Starting point

The query builder already has the expression tree and generates SQL for SELECT,
UPDATE and DELETE. Nothing executes that SQL, and the layer predates the Phase 1
codecs. Probes against the current code found four defects that execution would
turn into wrong results or crashes:

| Defect | Observed |
| --- | --- |
| Doubles lose precision | `0.1234567` is bound as `0.123457` |
| Comparisons are not checked | an `int32_t` column compared with `3.7` compiles |
| An unmapped member throws a `const char *` | `find_column` violates the no-throw rule |
| No NULL, enum or domain types | values go through `value_serializer`, not `postgres_codec` |

A whole-object `insert_query` also writes generated columns, so it would insert
`id = 0`. Phase 1 planned to move the legacy serde helpers onto the codecs, but
that was not done.

## Approaches

1. **Bind the existing builder to a session (chosen).** `db.select<User>()`
   returns a thin object holding the session and the existing query state. The
   expression tree, aliases and joins stay as they are; their value handling
   moves to the codecs.
2. **Write a new session-first query layer.** A cleaner surface, but it
   duplicates a tested expression tree and leaves two dialects to maintain.
3. **Pass free-standing queries to the session**, as in
   `db.all(select_all<User>().where(...))`. The smallest change, but not the API
   in the roadmap, and the entity is named away from the call that uses it.

## Query values

`postgres_codec<T>` becomes the only way a value reaches SQL. `value_serializer`,
`value_deserializer`, `to_params` and `from_result` are removed, along with their
tests. A user type that specialized `value_serializer` must specialize
`postgres_codec` instead.

Each query gets one rendering function that walks it once and returns
`std::expected<sql_command, pg::error>`, where `sql_command` holds the SQL and its
nullable parameters. `to_sql()` and `params()` are built on it, so placeholders
and parameters cannot fall out of order. `params()` changes type, because it must
now express NULL and report an encoding failure.

A query that names an unmapped member returns `errc::mapping_failure`. Nothing in
the query layer throws.

A whole-object `insert_query` skips generated columns, as `session::insert` does.

## Comparisons

`atlas::col()` gains the operators `==`, `!=`, `<`, `<=`, `>` and `>=`, and the
members `is_null()`, `is_not_null()`, `like()`, `in()`, `asc()` and `desc()`.
Predicates combine with `&&`, `||` and `!`. The named functions (`eq`, `and_` and
the rest) remain and share the same checks.

The column is always on the left: `42 == col(...)` does not compile.

A value is compared as the column's type, ignoring `std::optional`:

| Right-hand side | Rule |
| --- | --- |
| Integer, with an integer column | accepted; out of range returns `invalid_argument` when rendered, as for keys |
| Integer, with a floating-point column | accepted |
| Floating point, with an integer column | does not compile |
| `bool` mixed with any other type | does not compile |
| `std::nullopt` or an optional | does not compile; the message points to `is_null()` |
| Another column | must have the same type, ignoring `std::optional` |
| Anything else | must convert implicitly to the column's type, as `"Diego"` does to `std::string` |

`like()` requires a text column. Predicates keep SQL's NULL semantics, so
`!(col(&User::email) == "x")` does not match rows whose email is NULL.

## Reading rows

| Call | Result | No row | Several rows |
| --- | --- | --- | --- |
| `all()` | `std::vector<Entity>` | empty vector | all of them |
| `first()` | `std::optional<Entity>` | empty optional | the first |
| `one()` | `Entity` | `errc::not_found` | `errc::multiple_rows` |

**`one()` with several matches** fails with `multiple_rows`, as `get` already
does. `one()` states that exactly one row exists, and silently
choosing one would hide a missing constraint. A caller who wants any match uses
`first()`.

`first()` requests at most one row and `one()` at most two, so neither reads a
whole table. A smaller `limit()` still applies. `first()` without `order_by()` is
allowed and returns an arbitrary match.

Every result type is wrapped in `pg_awaitable`. A terminal renders its SQL and
parameters before returning and moves them into the coroutine, so the awaitable
does not depend on the temporary builder. It does depend on the session, as CRUD
already does. While a session has an active transaction, its queries fail with
`invalid_state`, also as CRUD does.

`db.select<User>()` covers one mapped entity. A predicate on another entity does
not compile. Joins and projections stay available in the builder but do not
execute until Phase 3.

## Targeted updates and deletes

`db.update<Entity>()` and `db.remove<Entity>()`, without arguments, start a
targeted statement. `execute()` returns the number of affected rows as
`std::uint64_t`, and zero is a success. This needs a new
`pg::result::affected_rows()`.

`set()` follows the comparison rules, except that it accepts `std::nullopt` for a
nullable column. Setting a generated column returns `invalid_argument`.

**Statements without `where()`:** `execute()` does not compile until the caller writes either `.where(...)` or `.all_rows()`. Changing a whole
table stays possible but has to be asked for, and a forgotten filter cannot reach
the database.

## Transaction options

`session::transaction()` and `pool::begin()` accept optional settings:

```cpp
auto tx = co_await db.transaction({
    .isolation = atlas::isolation_level::serializable,
    .access = atlas::access_mode::read_only,
});
```

An option left unset keeps the server's default. They are sent with `BEGIN`, so
they cannot apply late. Writing in a read-only transaction (SQLSTATE `25006`) gets
its own error code, `errc::read_only_transaction`.

## Prepared statements

Each `async_connection` keeps a bounded, least-recently-used cache from SQL text
to statement name. CRUD and `select` use it; raw `execute()` does not. Neither do
targeted `update` and `remove`: they return no columns, so after a column changes
type PostgreSQL cannot detect that a cached statement is out of date, and may
store a rounded or shifted value without an error.
`pool_config::statement_cache_size` sets the bound, and zero turns the cache off,
as needed behind a pooler that does not support prepared statements.

- `LIMIT` and `OFFSET` become parameters so paging reuses one statement.
- Statement names are `atlas_<prefix>_<backend pid>_<n>`. The prefix is 64
  random bits drawn when the connection opens, and `n` counts that connection's
  prepares, so a name is never reused. The pid alone is not enough: a pooler
  that keeps prepared statements may report one pid to several clients, which
  would then share names. A name stays within the 63 bytes PostgreSQL compares.
  If the platform has no random source, opening the connection still succeeds:
  the prefix is then mixed from the steady and system clocks, the cache's
  address and a process-wide count, so two connections opened in one clock tick
  still get different prefixes.
- An entry is recorded only after PostgreSQL acknowledges the prepare. A prepared
  statement survives a rollback, so the cache needs no transaction tracking.
- Evicted statements are closed on the server with `PQsendClosePrepared`.
- A replaced connection starts with an empty cache.
- After a schema change the server rejects a cached plan (`0A000`), and after
  `DEALLOCATE ALL` it no longer knows the statement (`26000`). In both cases the
  entry is dropped. Outside a transaction the statement is prepared again and
  retried once; inside one the error is returned, because PostgreSQL has already
  aborted the transaction.

`in()` produces one statement whatever the list's length, because SPEC-0007 sends
the list as one array parameter.

The default size is chosen from the benchmark below, not assumed here. If caching
does not help, the default is zero.

## Delivery

Each step is a separate pull request that leaves `main` usable.

1. Codec-based rendering, and `select` with `all`, `first` and `one`.
2. Operators, comparison checks, and targeted `update` and `remove`.
3. Transaction options.
4. Prepared statement cache, with a benchmark.

## Testing

- Unit tests cover exact SQL and parameters, each comparison rule's accepted
  cases, range errors, unmapped members, and NULL, enum and domain values.
- `atlas_rejects_invalid_mappings` gains a companion that compiles each forbidden
  comparison and an unfiltered `execute()`, and checks the message.
- PostgreSQL tests cover every terminal with zero, one and several rows, on a
  session and in a transaction; affected-row counts; injection payloads in
  predicates; isolation levels and read-only rejection.
- Cache tests cover reuse, eviction, a table altered between calls, and
  `DEALLOCATE ALL`, inside and outside a transaction.
- The benchmark is an opt-in target without new dependencies. It compares
  prepared with unprepared primary-key lookups and filtered selects.

## Breaking changes

- `params()` on every query returns nullable, fallible parameters.
- The legacy serde helpers are removed.
- Comparisons that used to compile and were wrong, such as an integer column with
  `3.7`, no longer compile.
- With step 4, generated SQL has placeholders for `LIMIT` and `OFFSET`.

## Deliberate exclusions

Executing joins, projections and aggregates; upserts; user-selected `RETURNING`;
row locks; CTEs; arrays; composite keys; streaming results; a callback form of
`transaction()`; the identity map; and Unit of Work.
