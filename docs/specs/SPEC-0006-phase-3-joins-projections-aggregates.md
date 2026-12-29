# SPEC-0006 — Phase 3 Joins, Projections and Aggregates

**Status:** Delivered
**Date:** 2026-12-20
**Areas:** data-mapper, queries
**Components:** include/atlas/runtime, include/atlas/query, include/atlas/postgres
**Related:** SPEC-0004, SPEC-0005, SPEC-0007, SPEC-0008, SPEC-0013, SPEC-0016
**Supersedes:** None
**Tracking:** jdiego/atlas#38

---

## Objective

Atlas aims to be for PostgreSQL what sqlite_orm is for SQLite, with a better
interface. Phase 2 runs queries that return whole entities of one table. Phase 3
lets a session run the queries an application writes next: columns from several
tables, joins, and totals per group.

```cpp
struct PostLine { std::string title; std::string author; };
constexpr auto atlas_view(PostLine *) {
    return atlas::make_view<PostLine>(atlas::field(&PostLine::title,  &Post::title),
                                      atlas::field(&PostLine::author, &User::name));
}

auto lines = co_await db.select<PostLine>()
    .from<Post>()
    .inner_join<User>(col(&Post::author_id) == col(&User::id))
    .order_by(col(&Post::id).desc())
    .all();                                       // std::vector<PostLine>

auto pairs = co_await db.select(&Post::title, &User::name)
    .from<Post>()
    .inner_join<User>(col(&Post::author_id) == col(&User::id))
    .all();                                       // std::vector<std::tuple<std::string, std::string>>
```

The same calls work on a `session` and on a `session_transaction`.

## Starting point

The builder already renders most of the SQL. `inner_join` and `left_join` take a
predicate. `table_instance` tags give self-joins their own alias. `atlas::select`
accepts columns, `atlas::all<Entity>()` and the aggregates `count`, `sum`, `avg`,
`min` and `max`. `count()` with no argument is `COUNT(*)`.

Four things are missing:

- The runtime's `entity_select` renders against `make_schema<Entity>()`, so a
  second entity does not compile. It also decodes every row with `decode_row`,
  so a partial row has no type to land in.
- The builder has no `GROUP BY` or `HAVING`, so a total can only cover the whole
  filtered table.
- Aggregates cannot be compared or ordered by.
- `decode_row` always starts at column 0, so it cannot read a second entity from
  the same row.

## Approaches

A query that returns something other than one whole entity needs a result type.
Four were compared on the same join, post titles with their author's name:

1. **Tuples, as sqlite_orm does.** `select(&Post::title, &User::name)` returns
   `std::tuple<std::string, std::string>`. Nothing to declare, but the caller
   reads `std::get<1>` or names the elements in a structured binding that nothing
   checks.
2. **A struct filled in column order.** `select<PostLine>(&Post::title, &User::name)`.
   Count and types are checked, but two columns of the same type in the wrong
   order compile and swap silently.
3. **A struct filled field by field in each query.**
   `select<PostLine>(into(&PostLine::title, &Post::title), …)`. It cannot swap
   columns, but every query names each field twice.
4. **A struct whose binding is declared once, next to the struct,** as
   `atlas_mapping` is for entities. The query stays short and cannot swap
   columns. A struct always means the same columns, so two shapes need two
   structs.

**Chosen: 1 when no result type is named, 4 when one is.** A quick query needs
no declaration, and a shape used in several places gets field names that the
compiler checks.

## Choosing what a query returns

| Call | Each row is |
| --- | --- |
| `select<Entity>()` | `Entity`, as in Phase 2 |
| `select<E1, E2, …>()` | `std::tuple<E1, E2, …>`, one whole entity per type |
| `select<View>()` | `View`, filled from its declared binding |
| `select(e)` with one expression | the expression's type, not a one-element tuple |
| `select(e1, e2, …)` | `std::tuple` of the expressions' types |

An expression is a member pointer, a `col(...)` reference (tagged or not), an
aggregate, or `atlas::all<Entity>()`, which yields the whole entity. So
`select(all<User>(), count(&Post::id))` returns `std::tuple<User, std::int64_t>`.

`all()`, `first()` and `one()` keep their Phase 2 meaning for every shape:
a vector, an optional, or exactly one row.

## Sources: FROM and joins

The entities a query may name are its FROM entity and every entity it joins.
`where()`, `order_by()`, `having()`, the `ON` predicates and the selected
expressions may only name those; any other entity does not compile, as a
predicate on another entity already fails in Phase 2.

- When every selected expression comes from one entity, that entity is the FROM
  entity and `.from<>()` is not needed. It is still accepted, as the first call
  after `select(...)`, and replaces the inferred entity:
  `select(&Post::title).from<User>().left_join<Post>(…)` reads posts starting from
  users.
- `select<E1, E2, …>()` takes `E1` as the FROM entity, and does not accept
  `.from<>()`. Each `E` is an entity or a `table_instance` of one, so a self-join
  can return both of its rows whole; the tuple holds plain entities.
- Otherwise `.from<Entity>()` is required, before any join. That covers a query
  that reads several entities, and one that names none, such as
  `select(count())`. Without it neither compiles, and the message points to
  `.from<>()`.
- Joining the FROM entity again needs a `table_instance` tag, as self-joins do
  today.
- An `ON` predicate may name the FROM entity, the entities joined before it, and
  the one it joins. PostgreSQL always rejects a predicate that names a later one,
  so it does not compile.
- `inner_join` and `left_join` are the joins a session runs.

**Aliases.** Today a table's alias is the first letter of its name, so `users`
joined with `user_roles` renders `u` twice and PostgreSQL rejects the query.
Each query now gives its sources distinct aliases. A source keeps its current
alias when no other source in the query has it, so the SQL of every query that
works today is unchanged. On a clash, the later sources in FROM-then-join order
get a number: `u`, `u2`, `u3`. An alias set with `Tag::alias` is never renamed, so
a source without one gives way to it even when it comes first. Two sources with
the same `Tag::alias` do not compile. Aliases are compared ignoring case, as
PostgreSQL does with unquoted names.

## Result types

| Expression | Type |
| --- | --- |
| A column of type `T` | `T` |
| A column of an entity brought in by `left_join` | `std::optional<T>`; a column that is already `std::optional<T>` stays so |
| `all<E>()`, or `E` in `select<E1, E2, …>()` | `E`; `std::optional<E>` when `E` comes from `left_join` |
| `count()`, `count(col)` | `std::int64_t` |
| `min(col)`, `max(col)` | `std::optional<T>`; a column that is already `std::optional<T>` stays so |
| `sum(col)` on an integer column | `std::optional<std::int64_t>` |
| `sum(col)` on `float` or `double` | `std::optional<float>` or `std::optional<double>` |
| `avg(col)` on a numeric column | `std::optional<double>` |

`min`, `max`, `sum` and `avg` are optional because PostgreSQL returns NULL when
no row matches. For `min` and `max` of a nullable column it returns the same NULL
when every value is NULL, so a nested optional would tell nothing more. `sum` and
`avg` on a non-numeric column do not compile.

PostgreSQL returns `numeric` for `SUM(bigint)` and for `AVG` of an integer
column. Its text form is read with the existing integer and floating-point
decoders: a sum outside `std::int64_t` fails with `errc::decoding_failure`
instead of wrapping, and an average is rounded to `double`. A `numeric` codec is
out of scope.

**A missing left-joined entity.** `std::optional<E>` is empty when `E`'s primary
key is NULL. An entity without a primary key is empty when every one of its
columns is NULL.

## Views

A view is a plain struct with a binding found by argument-dependent lookup, as
`atlas_mapping` is:

```cpp
struct AuthorStats { std::string author; std::int64_t posts; };
constexpr auto atlas_view(AuthorStats *) {
    return atlas::make_view<AuthorStats>(atlas::field(&AuthorStats::author, &User::name),
                                         atlas::field(&AuthorStats::posts,  atlas::count(&Post::id)));
}
```

- `field(member, expression)` takes any expression from the table above except
  `all<E>()`.
- The member's type must be the expression's result type. A field bound to a
  left-joined column must therefore be `std::optional`, or the query does not
  compile.
- Every member is bound exactly once, so a forgotten member does not compile.
  Atlas counts the members with a C++26 structured binding pack
  (`auto &[...members] = view;`), which needs the baseline of SPEC-0008. The
  count is the only thing taken from the struct: `field(...)` remains the only
  way a member is mapped, and no name or order is read from the declaration.
- A view must decompose as an ordinary aggregate: every non-static data member
  public and declared in the same class. A type with custom tuple-like
  decomposition, one that specializes `std::tuple_size`, is rejected, because
  its count would not be the count of its members.
- The view must be default-constructible; rows are decoded by assigning through
  the member pointers, as entities are.
- A view names no table. The query supplies FROM and the joins, and every entity
  the binding names must be in its sources.
- A type cannot be both a mapped entity and a view.

## Grouping

```cpp
auto top = co_await db.select<AuthorStats>()
    .from<User>()
    .inner_join<Post>(col(&Post::author_id) == col(&User::id))
    .group_by(&User::id)
    .having(atlas::count(&Post::id) >= 5)
    .order_by(atlas::count(&Post::id).desc())
    .limit(10)
    .all();
```

- `group_by(cols...)` takes member pointers or `col(...)` references. Calling it
  again adds columns.
- `having(predicate)` is allowed only after `group_by()`. Calling it again
  narrows, as `where()` does.
- Aggregates gain the comparison operators, `asc()` and `desc()`. A value is
  compared as the aggregate's result type, ignoring `std::optional`, under the
  Phase 2 comparison rules.
- `order_by()` accepts an aggregate.
- An aggregate inside `where()` or a join's `ON` predicate does not compile,
  because PostgreSQL always rejects both.

**Which columns may be selected.** Aggregates without `group_by()` total the
whole result, so a query without `group_by()` that selects both an aggregate and
a plain column or entity does not compile.

With `group_by()`, PostgreSQL decides. It accepts a selected column that is
grouped, inside an aggregate, or of an entity whose primary key is grouped, so
`group_by(&User::id)` lets the query select `User::name` or `all<User>()`. It
rejects any other column with SQLSTATE `42803`, which Atlas returns as the new
`errc::grouping_error`. Atlas does not check this itself: a member pointer is a
runtime value in `col(...)`, so the compiler cannot tell `group_by(&User::id)`
from `group_by(&User::age)`, and repeating PostgreSQL's rules in Atlas could
reject a query the server accepts.

## Prepared statements

Phase 2 caches a statement only when it returns every column a parameter is
compared with, so that a column whose type changes makes PostgreSQL reject the
cached statement instead of converting a value. Phase 3 keeps the rule: a query
uses the cache when every column or aggregate that a parameter is compared with,
in `where()`, an `ON` predicate or `having()`, also appears among its results.
Otherwise it runs unprepared, as targeted statements do. Returning an aggregate
over a column does not count as returning the column: `SUM` of a `smallint` and of
an `integer` are both `bigint`, so the result would not show that the column
changed type. The decision is made
while the query is rendered, by comparing member pointers, because the query's
type does not say which column of an entity a `col(...)` names. `LIMIT` and
`OFFSET` are not compared with a column and do not count.

## Delivery

Each step is a separate pull request that leaves `main` usable.

1. Expressions over one entity: `select(e...)` with tuples and single values, the
   aggregate result types, totals over a whole table, and `.from<>()` for a query
   whose expressions name no single entity.
2. Joins: the sources rules, distinct aliases, `.from<>()` with joins,
   `select<E1, E2, …>()`, `all<E>()` in an expression list, left-joined
   optionals, and `decode_row` from a column offset.
3. Grouping: `group_by()`, `having()`, aggregate comparisons and ordering, and
   `errc::grouping_error`.
4. Views: `make_view`, `field` and `select<View>()`. This step needs the C++26
   baseline of SPEC-0008 and lands after it; steps 1 to 3 do not depend on it.

## Testing

- Unit tests cover the SQL and parameters of every shape, the result type of
  every expression, self-joins, aliases with and without a clash, and the cache
  decision, including two columns of one entity with the same C++ type.
- `atlas_rejects_invalid_queries` gains cases that must not compile: an entity
  outside the sources, several entities without `.from<>()`, an aggregate mixed
  with a plain column without `group_by()`, an aggregate in `where()` or in
  an `ON` predicate, `having()` without `group_by()`, two sources with the same `Tag::alias`, a view
  field of the wrong type, a non-optional field bound to a left-joined column, a
  member bound twice or not at all, a view that specializes `std::tuple_size`,
  and a type that is both entity and view.
- PostgreSQL tests run every shape on a session and in a transaction, with zero,
  one and several rows; a join of two tables whose names start with the same
  letter; a left join with and without a match, for an entity with and without a
  primary key; an ungrouped column, which returns `errc::grouping_error`; `sum`
  beyond `std::int64_t`; `avg` of integers; and `min`, `max`, `sum` and `avg`
  over no rows.

## Breaking changes

- A builder query that names a table under one instance and reads it under
  another, as in `select(col<mgr>(&User::id)).from<User>()`, no longer compiles.
  PostgreSQL accepted it only when both instances happened to get the same alias.
  Use the same instance in both places.
- `pg::errc` gains `grouping_error`, so a `switch` over it with no `default` needs
  a new case.

Every other existing call keeps its SQL and results; the rest is added.

## Deliberate exclusions

Right and full joins; `DISTINCT` and `COUNT(DISTINCT …)`; computed expressions
and SQL functions in the select list; subqueries, CTEs, `UNION` and window
functions; loading related entities through relationships; shortcuts such as
`db.count<User>()`; a `numeric` codec; array parameters, which SPEC-0007 covers;
and every exclusion SPEC-0005 lists that this spec does not take up.
