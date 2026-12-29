# SPEC-0007 — Array Parameters for in()

**Status:** Delivered
**Date:** 2026-12-20
**Areas:** queries
**Components:** include/atlas/query, include/atlas/postgres
**Related:** SPEC-0005, SPEC-0006, SPEC-0016
**Supersedes:** None
**Tracking:** jdiego/atlas#62

---

## Objective

Make `in()` send its list as one array parameter, so a query has the same SQL
text whatever the list's length:

```cpp
auto some = co_await db.select<User>()
    .where(col(&User::id).in(ids))
    .all();                       // WHERE u."id" = ANY($1)
```

## Starting point

`in()` renders `col IN ($1, $2, …)` with one parameter per element, and `FALSE`
for an empty list. Each list length is a different statement, so the prepared
statement cache (SPEC-0005) holds one entry per length, and a query that pages
through lists of varying size fills it. SPEC-0005 bounds the effect and leaves
the fix to this spec.

Parameters are sent as text with no type, so PostgreSQL infers each from where
it appears. In `col = ANY($1)` it infers `$1` as an array of the column's type.

## Approaches

1. **`col = ANY($1)` with one array parameter (chosen).** One statement for every
   length, including zero. `x = ANY(array)` has the same NULL semantics as
   `x IN (list)`.
2. **Pad the list to a few fixed lengths** (1, 2, 4, 8, …) by repeating its last
   element. Fewer statements, but still several, and the SQL depends on a
   padding rule.
3. **`col IN (SELECT unnest($1))`.** One statement as well, but a subquery that
   the planner handles less directly than `= ANY`.

## Rendering

`in()` renders `col = ANY($N)`. An empty list binds an empty array and returns no
rows, so the `FALSE` special case goes away. `!col.in(...)` renders
`NOT (col = ANY($N))`.

Each element is still checked under the Phase 2 comparison rules before it is
encoded: an integer out of the column's range returns `errc::invalid_argument`
when rendered, as it does now.

## Encoding the array

The array is written in PostgreSQL's text form, `{…}`:

- Each element is encoded by the column type's `postgres_codec`, as a single
  parameter would be.
- Every element is written in double quotes, with `"` and `\` escaped by a
  backslash, so spaces, commas, braces and the word `NULL` inside a value are
  read back as written.
- The encoder is internal to the query layer. `postgres_codec<std::vector<T>>`
  is not added: `std::vector<std::uint8_t>` already means `bytea`, and a public
  array codec would suggest that entities can map array columns.

Elements cannot be NULL: `in()` does not accept optionals, under the comparison
rules.

## Delivery

One pull request.

## Testing

- Unit tests cover the SQL and the single parameter for an empty list, one
  element and several, for text with quotes, backslashes, commas, braces, spaces
  and the word `NULL`, and for integers, `double`, `bool`, enums, UUIDs and
  timestamps.
- An out-of-range integer element still returns `invalid_argument`.
- PostgreSQL tests run `in()` and `!in()` with lists of length 0, 1 and several
  against text, integer, enum and domain columns, and check that lists of
  different lengths reuse one cached statement.

## Breaking changes

- The SQL of `in()` changes from `IN (…)` to `= ANY($N)`, and `params()` holds one
  array parameter instead of one per element.

## Deliberate exclusions

Array columns in entities; decoding arrays from results; a public array codec;
and `<> ALL` or other array operators.
