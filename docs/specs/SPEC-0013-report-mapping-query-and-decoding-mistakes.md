# SPEC-0013 — Mapping, Query and Decoding Mistakes Are Reported

**Status:** Delivered
**Date:** 2026-12-25
**Areas:** data-mapper, queries
**Components:** include/atlas/schema, include/atlas/query, include/atlas/postgres, include/atlas/migrate
**Related:** SPEC-0004, SPEC-0005, SPEC-0006, SPEC-0010, SPEC-0016
**Supersedes:** None
**Tracking:** jdiego/atlas#75
**Approved-by:** Diego Saraiva

---

## Context

Atlas promises that a mistake in a mapping does not compile, and that a database value it cannot read is an error. Some cases break that promise:

| Code or value | Today |
|---|---|
| `make_column("id", &User::id, 42)` | Compiles, and the `42` is ignored. Forgetting `default_value(...)` looks the same |
| Two columns with the same name | Does not compile, but the message does not say which name |
| A foreign key to a member that is not mapped | `create_schema_sql()` throws a `const char*`, which `catch (const std::exception &)` misses |
| `insert<User>().set(&User::name, "Bob")`, the example in the header | Does not compile |
| `insert<User>().set(...).value(user)`, or the reverse order | Compiles, and what was given first is ignored |
| `eq(&Employee::manager_id, col<Manager>(&Employee::id))` | Refused as a self-join mistake. It is the join in the README, and `==`, `ne` and `lt` accept it |
| `77` stored in a column of type `enum plain { a, b }` | Undefined behaviour |
| `1900-01-01 00:00:00-03:06:28`, which PostgreSQL sends for old dates in some time zones | An error |
| `2024-01-01 -5:00:00+00`, which is malformed | Decodes |

All of these were reproduced at commit `460c4ec`.

## Decision

A mistake in a mapping or a query does not compile where the compiler can see it. A value from the database is decoded correctly or is an error.

### Rules: mappings

1. `make_column` accepts only the constraints of Atlas: `primary_key()`, `not_null()`, `unique()`, `generated()`, `default_value(...)` and `references(...)`. Any other argument does not compile, and the error names the concept `is_constraint`.
2. When two columns share a name, or a member is mapped twice, the error of `mapping_of` keeps its present text and adds the table and the column names.
3. `create_table_sql()` and `create_schema_sql()` throw `std::invalid_argument` when a foreign key references a member that is not mapped. The message names the column that has the foreign key and the table it references. `make_schema<...>()` does not compile when it holds both entities, because there the compiler sees both mappings. It says nothing about a foreign key to an entity outside the schema, since queries build schemas with only the entities they use.

### Rules: queries

4. `insert<T>().set(member, value)` converts and checks the value as `update<T>().set(member, value)` does: a value of the wrong kind does not compile, and one out of the column's range makes `to_command()` return `invalid_argument`. `std::nullopt` becomes valid for a nullable column, and `{}` stays valid. A column is not a value here, and does not compile.
5. `set(...)` after `value(entity)`, `value(entity)` after `set(...)` and a second `value(entity)` do not compile. The error says that an insert takes either `value()` or `set()`. `insert<T>()` alone still renders `DEFAULT VALUES`.
6. `eq` compares two columns whenever `==` does, with the same SQL: tagged or not, in either order. Comparing an aggregate with `eq` is not part of this.

### Rules: decoding

7. The built-in codec accepts an enum only if its underlying type is fixed, as in `enum class status` or `enum status : int`. Another enum without its own `postgres_codec` does not compile in a query, in the DDL functions or in `describe()`, and all of them give the same error. It says to declare the underlying type or write a codec. The README says how to keep the column's type: `enum plain { a, b }` is a `BIGINT` column today and stays one as `enum plain : unsigned int`, while `: int` makes it an `INTEGER`.
8. A timestamp offset may have seconds: `-03:06:28`. Each of its minutes and seconds is from 00 to 59.
9. Each number in a timestamp is one or more digits. A sign inside one, or a decimal point with no digit after it, gives `decoding_failure`.
10. [SPEC-0010](SPEC-0010-generate-postgresql-migrations.md), rule 6, and the header comment of `describe.hpp` list the enum of rule 7 among what `describe()` refuses to compile.

## Non-goals

- **`DateStyle`, `infinity` and years outside 1 to 9999.** Decided in [jdiego/atlas#73](https://github.com/jdiego/atlas/issues/73) and delivered in [jdiego/atlas#103](https://github.com/jdiego/atlas/pull/103).
- **Checking rule 3 in `mapping_of`.** Two entities that reference each other would each need the other's mapping first.
- **Refusing a value that no enumerator of an `enum class` has.** It is defined behaviour, and the check needs the list of enumerators.
- **Deleting `find_column`.** Decided in [jdiego/atlas#70](https://github.com/jdiego/atlas/issues/70) and delivered in [jdiego/atlas#99](https://github.com/jdiego/atlas/pull/99).
- **Rendering `session::insert` through the insert builder.**

## Acceptance

- Each row of the table in Context has a test. The ones that must not compile are compile-failure cases that check the message, on GCC and Clang.
- `insert<T>().set()` still accepts a generated column, `{}`, and several calls in a row, and now accepts `std::nullopt` for a nullable column.
- A foreign key of an entity to itself, and two entities that reference each other, compile and give the DDL they give today. With an unmapped member, neither compiles in `make_schema<...>()`, and with `make_storage(...)` both the DDL functions and `describe()` report it.
- `insert<T>().set()` refuses `3.9` for an integer column at compile time, as `update` does.
- `enum plain : unsigned int` gives a `BIGINT` column.
- `enum class`, an enum with a fixed type, and an enum with its own `postgres_codec` still encode and decode.
- Every timestamp that decodes today and is not malformed gives the same value.
- A row with a date of 1900 in `America/Sao_Paulo` is read from PostgreSQL 18.
- The README lists rule 1 with the mistakes that `mapping_of` rejects, and rule 7 with the supported types.
