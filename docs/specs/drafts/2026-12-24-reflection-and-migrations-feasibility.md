# Atlas: C++26 reflection and automatic migrations

**Status:** Draft. Feasibility study, not an approved spec
**Date:** 2026-12-24

Architectural review and feasibility study, 2026-12-24. Repository at commit `0be6fa0`. No source file was changed, and nothing proposed here has been implemented.

Paths such as `schema/ddl.hpp` are relative to `include/atlas/`. "Ariga's Atlas" is the separate migration tool of the same name.

## 1. Executive summary

**Build the migrations. Let reflection wait.** They are independent projects of very different value.

- **Migrations are feasible now, without reflection.** The mapping already holds what a migration generator needs for every schema Atlas can express: names, types, nullability, keys, unique columns, foreign keys and defaults. What it lacks is vocabulary, such as indexes and composite keys.
- **Reflection offers little today.** It would remove one repeated string per column. Of the compilers Atlas supports, only GCC 16 has it, behind an experimental flag. Clang 23 and Apple Clang 21 do not.
- **`col()` and the query DSL should not change.** The one real gain, catching unmapped columns at compile time, is possible with ordinary member pointers.
- **If reflection is adopted later, users never need `^^`.** `make_column(&User::email, unique())` can infer the name by itself. That is a better design than the brief's `make_column<^^User::email>(unique())`.
- **Fix the DDL generator first.** I found six defects. One produces invalid SQL for any string default that contains a quote.
- **Store SQL plus a JSON schema snapshot per migration** (*format agreed on 24 December 2026*), instead of replaying operations as Django does. Section 14.1 compares it with JSON operations.
- **SQLite and MySQL support is planned for later**, with each application using one database. It is a follow-up with its own spec (section 17.1), but the migration format allows for it from the start.
- **Two claims in the brief need correcting.** ODB already generates versioned migrations from C++ mappings, so this would not be a first. And `atlas migrate` is already a command of Ariga's Atlas, so the tool needs another form.

| Proposal | Verdict |
|---|---|
| DDL fixes, `describe()`, offline `make` and `check` | **GO** |
| Migration runner | **CONDITIONAL GO**, after the generator has been used |
| Inferred column names | **CONDITIONAL GO**, when a released Clang supports it |
| Automatic mapping | **DEFER** |
| Internal reflection rewrite, reflection in queries | **NO-GO** |

The smallest useful version is phases 0 to 2 of the roadmap: correct DDL, a described schema, and a command that writes the next migration without a database.

## 2. Current Atlas architecture

Atlas is a PostgreSQL-only asynchronous client and Data Mapper: about 11,300 lines of headers and sources, with 12,500 lines of tests. There is one database, one driver (libpq 18 or newer) and no dialect layer. The brief asks for an analysis of "database drivers" and "dialect abstractions". Atlas has neither, by design: the README says PostgreSQL behaviour is "modeled directly rather than hidden behind a lowest-common-denominator database abstraction". That describes the code today. SQLite and MySQL support is now planned as a follow-up (section 17.1).

```
 domain structs (no Atlas dependency)
        │  ADL: constexpr atlas_mapping(User*)        schema/mapping.hpp:19
        ▼
 table_t<Entity, column_t<Entity, T Entity::*, Constraints...>...>
        │                                             schema/table.hpp:68, column.hpp:48
        ├── validation (static_assert)                schema/validation.hpp, mapping.hpp:37
        ├── CREATE TABLE text                         schema/ddl.hpp
        ├── CRUD commands                             runtime/crud.hpp
        ├── row decoding                              postgres/codec.hpp:466
        └── query rendering via storage_t             query/sql_serialize.hpp
                     │
                     ▼
 session / session_transaction → database → pool → async_connection → libpq
```

Three facts matter for this study.

- **The mapping is already a unified metadata layer.** `table_t` is one constexpr value, and every subsystem reads it through `for_each_column` or `try_find_column`. The "unified metadata" box in the brief's section 4.4 exists today.
- **Column names are explicit strings.** Nothing depends on the C++ member name, so nothing needs reflection to recover it.
- **There is also a blocking connection.** `atlas::pg::connection` (`include/atlas/pg/connection.hpp`) has a synchronous `exec()` that uses `PQexec` (`src/pg/connection.cpp:335`), so it accepts several statements in one call. The async path uses `PQsendQueryParams` (`src/async/async_connection.cpp:246`), which accepts one. A migration runner should use the blocking one.

## 3. Existing architectural principles

These come from `README.md`, `CLAUDE.md` and the specs. The proposals below keep all of them.

| Principle | Where it is stated |
|---|---|
| Entities are plain values, with no base class or persistence methods | README, "Design"; SPEC-0004 |
| Mapping is external and found through ADL | README; SPEC-0004, "Public model" |
| No reflection, no generated code, no hidden database access | SPEC-0004, "Objective" |
| Database failures are `std::expected`, not exceptions | `CLAUDE.md`, "Conventions" |
| DDL, SELECT, parameters and decoding share the column declaration order | `CLAUDE.md`, "Invariants" |
| libpq stays a private dependency | `CLAUDE.md`, "Conventions" |
| "sqlite_orm for PostgreSQL, with a better interface" | SPEC-0006, "Objective" |
| C++26 is the baseline, but reflection was explicitly excluded from that change | SPEC-0008, "Deliberate exclusions" |

SPEC-0004 and SPEC-0008 leave reflection out of their own scope. They do not forbid it, but a reflection feature needs its own spec.

## 4. Current implementation status

| Area | Status | Evidence |
|---|---|---|
| Mapping DSL, compile-time validation | Implemented | `schema/*.hpp`; nine rejected mappings in `test/cmake/check_invalid_mappings.cmake` |
| Codecs, including enums through their underlying type | Implemented | `postgres/codec.hpp:421` |
| CRUD by a single primary key | Implemented | `runtime/crud.hpp` |
| Select, joins, projections, aggregates, grouping, views | Implemented (SPEC-0005, SPEC-0006) | `query/`, `runtime/select.hpp` |
| Targeted update and remove, transactions, savepoints, statement cache, pool | Implemented | `runtime/targeted.hpp`, `src/async/` |
| `CREATE TABLE` generation | Partial, with defects (section 5) | `schema/ddl.hpp` |
| Foreign keys | Partial: single column, no actions, no name | `schema/constraints.hpp:44` |
| Array parameters for `in()` | Planned, approved | SPEC-0007 |
| Composite primary keys | Missing; "reserved for a later phase" | README, "CRUD"; rejected in `mapping.hpp:48` |
| Indexes, CHECK, multi-column UNIQUE, expression defaults, computed columns | Missing | no type in `constraints.hpp:109-116` |
| `ALTER`/`DROP` generation, schema diff, migrations, live-schema validation | Missing; only mentioned as extension points | comments in `ddl.hpp:19-21`, `storage.hpp:14-16` |
| Reflection | Missing | no use of `^^` or `<meta>` in the tree |
| Benchmarks | One: the statement cache | `benchmark/statement_cache.cpp` |

There is no written roadmap beyond the spec catalog. SPEC-0006 is delivered and all its issues are closed, so SPEC-0007 is the only approved work outstanding.

## 5. Existing capabilities and limitations

### 5.1 Defects found in the DDL path

I confirmed these by compiling and running small programs against the current headers, outside the repository. They matter now, and any migration generator would inherit them.

| # | Defect | Result | Location |
|---|---|---|---|
| D1 | A string default is not escaped | `default_value(std::string("O'Reilly"))` gives `DEFAULT 'O'Reilly'`: invalid SQL, and an injection path if the value is not a constant | `ddl.hpp:54` |
| D2 | A default is not checked against the column type, and two are accepted | `default_value(1), default_value(2)` on a text column gives `TEXT NOT NULL DEFAULT 1 DEFAULT 2` | `ddl.hpp:109-117` |
| D3 | An enum member works in CRUD but not in DDL | `incomplete type 'atlas::pg_type<Level>'`; the codec covers enums, `pg_type` does not | `codec.hpp:421` and `type_traits.hpp:44` |
| D4 | Tables are created in the order given, and foreign keys are inline | Two tables that reference each other cannot be created; a child listed before its parent fails | `ddl.hpp:119-141` |
| D5 | Without a storage argument, a foreign key becomes a SQL comment | The table is created without its constraint, and nothing reports it | `ddl.hpp:127` |
| D6 | `default_value("x")` does not compile | The error is about array conversion inside `constraints.hpp`, not about the mapping | `constraints.hpp:59` |

D5 is deliberate and tested, but it is the wrong default for anything that feeds a migration.

**Update, 24 December 2026:** all six are fixed after this study, so the table and the line numbers describe the code before that change.

### 5.2 Metadata available for a schema

| Schema element | In the mapping today? | Note |
|---|---|---|
| Table name, with schema | Yes | `"app.users"`; a dot separates the schema |
| Column names and order | Yes | explicit strings |
| SQL type | Yes, per C++ type | `pg_type<T>::sql_name`; no per-column override, so `varchar(80)` or `jsonb` needs a domain type |
| Nullability | Yes | `std::optional` or `not_null()` |
| Single primary key | Yes | |
| Single-column UNIQUE | Yes | unnamed |
| Foreign key target | Yes | resolved through `storage_t`; no `ON DELETE`, name or deferral |
| Identity | Yes | `generated()` without a default |
| Literal default | Yes, with D1, D2 and D6 | |
| Expression default, such as `now()` | No | `generated()` with no literal default is rejected for non-integers (`ddl.hpp:91`) |
| Composite keys, multi-column UNIQUE, CHECK, indexes | No | `make_table` accepts only columns (`table.hpp:134`) |
| Constraint names | No | needed to drop or rename one |
| Rename history | No | cannot be derived from a mapping |

So the mapping is enough to migrate exactly the schemas Atlas can express today, and no more. It is the vocabulary that limits migrations, not the lack of reflection.

### 5.3 Other limits that affect the proposal

- **Members inherited from a base class cannot be mapped directly.** `&Derived::x` has type `T Base::*`, so `make_table` rejects it (`table.hpp:135`).
- **An unmapped member is invisible.** A struct member with no column is legal, is default-initialised on read and is never written. That is right for transient members, but a forgotten one looks the same.
- **An unmapped column in a query is a runtime error.** `col(ptr)` receives the pointer as a function argument, so `serialize_column_ref` can only return `errc::mapping_failure` (`sql_serialize.hpp`).
- **A returned pool connection is not reset.** `is_reusable()` checks only that it is alive and idle (`async_connection.cpp:513`), so a session advisory lock or a `SET` would stay on it. A migration runner must own its connection.

## 6. Public API audit

The default is KEEP. Every other row says why.

| API | Decision | Reason |
|---|---|---|
| `col(&T::m)`, `col<Tag>(&T::m)`, `column_ref` | **KEEP** | Typed, short and composable. A reflection form adds nothing (6.1) |
| Operators, `like`, `in`, `is_null`, `asc`, `desc`, named predicates | **KEEP** | Their checks depend on types, which member pointers already carry (`comparison.hpp:56-134`) |
| `select`, `all<E>()`, `inner_join`, `left_join`, `group_by`, `having`, `order_by` | **KEEP** | |
| `count`, `sum`, `avg`, `min`, `max` | **KEEP** | |
| `make_view`, `field`, `atlas_view` | **KEEP** | Already checks completeness, through C++26 structured binding packs |
| `update().set()`, `remove().where()`, `all_rows()` | **KEEP** | |
| `insert`, `find`, `get`, `update`, `remove`, `transaction` | **KEEP** | |
| `make_column(name, &T::m, ...)` | **KEEP**; **ADD OVERLOAD** later (conditional) | `make_column(&T::m, ...)`, with an inferred name, removes one repeated string and needs no `^^` (7.3) |
| `make_column<^^T::m>(...)` | **REJECT** | Same result as the row above, with a second syntax to learn |
| `make_table<T>(name, columns...)` | **KEEP**; **ADD CAPABILITY** | Accept table-level elements (composite keys, indexes, CHECK). Needs no reflection |
| `references<E>(&E::m)` | **KEEP**; **ADD CAPABILITY** | `on_delete(...)`, `on_update(...)` |
| `default_value(v)` | **KEEP**, fix D1, D2 and D6; **ADD CAPABILITY** | `default_sql("now()")` for expressions |
| `generated()`, `primary_key()`, `unique()`, `not_null()` | **KEEP** | |
| `mapping_of`, `make_schema`, `storage_t`, `table_t`, `column_t` | **KEEP** | This is the shared metadata |
| `create_table_sql` | **KEEP**, fix D1 to D4 | |
| `pg_type<T>` | **KEEP**; **ADD CAPABILITY** | Cover enums, to match the codec |
| `postgres_codec<T>` | **KEEP** | Enum-to-text codecs through reflection: **DEFER** |
| `describe(storage)`, migration tooling | **ADD CAPABILITY** | New, and needs no reflection |
| `auto_columns()` | **DEFER** | Section 11, alternative C |
| `col<^^T::m>()` | **REJECT** | 6.1 |
| Reflection replacing `for_each_column`, codecs or CRUD | **REJECT** | Section 7.4 |

### 6.1 Why `col()` should stay as it is

The best argument for `col<^^User::email>()` is type safety. A query that uses an unmapped member fails when it runs, and a template argument could make it fail when it compiles.

That gain does not need reflection. A member pointer is itself a valid template argument, and the mapping lookup already works in constant expressions. On GCC 16.2, Clang 23.1 and Apple Clang 21, this compiles today against the current headers, with no reflection:

```cpp
constexpr auto t = atlas::mapping_of<User>();
static_assert( t.try_find_column(&User::email).has_value());
static_assert(!t.try_find_column(&User::scratch).has_value());
```

If compile-time detection of unmapped columns becomes a priority, `col<&User::email>()` would deliver it on every supported compiler. I would defer even that until someone reports the runtime error as a real problem.

## 7. C++26 reflection feasibility

### 7.1 What the standard gives

| Feature | Paper | State |
|---|---|---|
| Static reflection, `^^`, splicing | P2996R13 | Adopted into C++26, June 2025 ([N5015](https://www.open-std.org/jtc1/sc22/wg21/docs/papers/2025/n5015.html)) |
| Expansion statements, `template for` | P1306R5 | Adopted, same meeting |
| `define_static_string`, `define_static_array` | P3491R3 | Adopted, same meeting |
| Annotations | P3394R4 | Adopted, but not wanted here: they would put persistence settings inside domain types |

**C++26 itself is not published yet.** Its first DIS ballot was disapproved, mostly over contracts, and a second was due to start this month ([N5071](https://www.open-std.org/jtc1/sc22/wg21/docs/papers/2026/n5071.html)). Reflection wording is still being corrected: "consteval-only values" was adopted as a defect report in June 2026 ([N5055](https://www.open-std.org/jtc1/sc22/wg21/docs/papers/2026/n5055.html)).

### 7.2 What can be inferred

I tested these on GCC 16.2.0 with stand-in types, not with Atlas code.

| From a struct | Possible? | Detail |
|---|---|---|
| Member name, type and order | Yes | Order is declaration order, by the standard |
| Nullability through `std::optional` | Yes | Atlas already gets this from the member pointer's type |
| The same `column_t` type and value as the explicit form | Yes | An overload that calls the existing factory compiled, with identical type and value (7.3) |
| A mapped type with no PostgreSQL equivalent | Yes | Can be rejected at compile time |
| Private members | Only with an access context from the user, or `unchecked()` | A library's own context does not see them |
| Inherited members | Not directly | Only direct members are listed; bases need separate traversal |
| Enumerator names | Yes | The one thing here that Atlas has no other way to get |
| Intent, such as "do not persist this" | **No** | No type information says so |

### 7.3 Member pointers and reflection

- **Reflection to member pointer works directly:** `&[:^^User::email:]` is `&User::email`. This is why an overload is enough and no second implementation is needed.
- **Member pointer to reflection has no direct route.** `reflect_constant(&User::email)` reflects a value, not the member, so it has no identifier ([meta.reflection.result](https://eel.is/c++draft/meta.reflection.result)).
- **A library can still find the name.** It lists the members of the class and compares each `&[:m:]` with the pointer it received. The pointer can be an ordinary function argument.

The last point changes the proposal. This compiles on GCC 16.2 and gives the same type and value as the explicit form:

```cpp
make_column(&User::email, unique())      // name inferred: "email"
```

**It is a better extension than the brief's `make_column<^^User::email>(unique())`.** It keeps the member-pointer style that `col()` uses, and user code never contains `^^`. Reflection stays an implementation detail of one header.

Limits, all tested:

- Two members of a union compare equal, so a match must be unique or be rejected. A careless version returns the wrong name.
- Members of an anonymous union are not found; the call then fails to compile and asks for a name.
- Private members work wherever `&T::m` itself is allowed.

| 1,000 columns, 50 per struct, stand-in types | Median of 5 | Extra per column |
|---|---|---|
| `make_column("email", &User::email)` | 0.83 s | |
| `make_column<^^User::email>()` | 0.91 s | about 0.1 ms |
| `make_column(&User::email)` | 1.17 s | about 0.3 ms |

### 7.4 Internal improvements

| Area | Today | With reflection | Verdict |
|---|---|---|---|
| Tuple traversal | One fold in `for_each_column` (`table.hpp:78`) | `template for` | **NO-GO**: replaces three lines, and Clang 23 rejects the form needed |
| Member access | `e.*member_ptr` (`column.hpp:71`) | Splice | **NO-GO**: no gain |
| Hydration, parameter binding, CRUD | Driven by the mapping | Driven by the struct | **NO-GO**: would bypass the external mapping |
| SQL type mapping | `pg_type<T>` specialisations | Reflect on types | **NO-GO**: a type-to-type table is what specialisation is for |
| View completeness | Structured binding packs (`view.hpp:110-117`) | Member queries | **NO-GO** as a rewrite. Reflection could name the missing member, and count members of non-aggregates |
| Query validation | Concepts and tailored messages (`comparison.hpp:115`) | None | **NO-GO** |
| Forgotten entity members | Not detected | Report by name | **DEFER**: binding packs can already detect the count on every compiler |
| Enum stored as text | A hand-written codec | Generic name conversion | **DEFER**, but the strongest future case. Renaming an enumerator would then change stored data |
| Duplicate checks, constraints, schema validation | `validation.hpp`, 92 lines | None | **NO-GO** |
| Bulk operations | Do not exist | None | Unrelated to reflection |

**Internal adoption would not reduce complexity today.** Every compiler Atlas supports would have to build the same code, so the old path would have to stay and the result would be two implementations.

### 7.5 A cost the brief does not mention

Inferred names tie the database to C++ spelling. With `make_column("email", &User::email)`, renaming the C++ member changes nothing in the database. With an inferred name, the same refactor changes the schema, and a migration generator sees a dropped and an added column. The repeated string is redundant only until someone renames something. This is the main reason to keep the explicit form as the documented default.

### 7.6 Performance and compile time

**Run time:** no change is expected, because both forms produce the same `column_t`. No benchmark is needed.

**Compile time**, all on GCC 16, since no other released compiler has the feature:

- One preprint measured, per 16-field struct, 0.22 ms for structured binding packs, 0.82 ms for reflection over a constant array, and 1.72 ms for reflection over a span ([arXiv 2611.30250](https://arxiv.org/abs/2611.30250), single author).
- The same paper found that the flag alone makes code without reflection up to 1.26 times slower per type.
- Including `<meta>` added about 155 ms to an empty file on a GCC 16.0.1 prerelease ([Romeo](https://vittorioromeo.com/index/blog/refl_compiletime.html)).
- I timed two existing Atlas test files, three runs each on a shared machine, parsing only. `test_joins.cpp` took 2.0 to 2.2 s with and without `-freflection`. `test_views.cpp` went from about 1.6 s to about 1.8 s. Adding `<meta>` to the DDL header, which already pulls in much of the standard library, made no visible difference. Treat all of this as indicative.

Three more things need POC 12 before anyone makes a claim: cost on real mappings, peak memory, and binary size. I found no published data for an ORM.

## 8. Compiler compatibility

| Compiler | Atlas supports it | Reflection | Checked how |
|---|---|---|---|
| GCC 16.2 | Yes; Linux CI | Yes, with `-freflection`; the manual calls it [experimental](https://gcc.gnu.org/onlinedocs/gcc-16.2.0/gcc/C_002b_002b-Dialect-Options.html) | Ran it here |
| GCC 17 | Not released | On by default in C++26 mode, according to the [development manual](https://gcc.gnu.org/onlinedocs/gcc/C_002b_002b-Dialect-Options.html) | Documentation |
| Clang 23.1 | Yes; macOS CI | **No**; expansion statements partial ([status](https://clang.llvm.org/cxx_status.html)) | Ran it here |
| Apple Clang 21 | Yes | **No** | Ran it here |
| Bloomberg's Clang fork | No | Yes, but its own page says not to use it for production ([P2996.md](https://github.com/bloomberg/clang-p2996/blob/p2996/P2996.md)) | Documentation |
| MSVC | No | I found no implementation and no announced plan | Absence, not a statement |

GCC's tracker has about 70 open reports with "reflection" in the title, some of them compiler crashes with `-g` or modules.

**Two different questions:**

1. *Applications that never write `^^`.* Supported at no cost, permanently. With the overload in 7.3, no application ever needs to write it.
2. *Building Atlas on a compiler without reflection.* Also free, provided reflection stays in one optional header. Requiring it would drop Clang and Apple Clang, and with them the macOS CI job.

**Isolation rule.** `atlas/reflect.hpp` is not included by `atlas/atlas.hpp`. It stops with a clear `#error` when `__cpp_impl_reflection` is missing, as `detail/baseline.hpp` does for binding packs. Atlas must never add `-freflection` to its public compile options: the consumer turns it on. Nothing else in the library may use it.

**Gate for starting phase 5.** All of these:

- GCC no longer calls the feature experimental.
- A released upstream Clang supports it, including member queries, splicing and `template for`.
- C++26 is published.

I found no target release for Clang. If a GCC-only convenience is acceptable to you, the overload is small enough to ship sooner; that is decision 5 in section 19.

## 9. Automatic migration feasibility

**Feasible, and it needs no reflection.** Section 5.2 shows that the mapping already holds everything for the schemas Atlas can express. Section 14 gives the design. The main choices are these.

**How to know the previous schema.** This is the central decision, and existing tools answer it in three ways:

| Family | Example | Needs a database to generate | Fit |
|---|---|---|---|
| Replay typed operations | [Django](https://github.com/django/django/blob/main/django/db/migrations/graph.py) | No | Poor. Migrations written in C++ would have to compile before planning. Operations in JSON would not, but raw SQL stays opaque in both, so Django needs `SeparateDatabaseAndState` |
| Stored snapshot | [EF Core](https://learn.microsoft.com/en-us/ef/core/managing-schemas/migrations/) | No | **Good.** Migrations stay plain SQL |
| Run the SQL in a scratch database and inspect it | [Prisma](https://github.com/prisma/prisma-engines/blob/main/schema-engine/ARCHITECTURE.md), Ariga's Atlas | Yes | Good as a CI check |

EF Core shows the weak point of snapshots. It keeps a single shared file, and Microsoft warns that migrations from parallel branches can corrupt later ones; EF Core 11 adds the last migration's id to force a merge conflict ([docs](https://learn.microsoft.com/en-us/ef/core/managing-schemas/migrations/teams)). Storing one snapshot *per migration*, each naming its parent, lets `check` detect the fork. A one-line `head` file makes Git report it even earlier, at merge time.

**What to take from Django:** the workflow, the `--check` mode for CI, asking before treating a change as a rename, and operations ordered by dependency. **What to do differently:** Django stores no checksum of applied migrations ([recorder](https://github.com/django/django/blob/main/django/db/migrations/recorder.py)) and takes no lock ([ticket 30490](https://code.djangoproject.com/ticket/30490), closed as wontfix). Atlas should have both; each is cheap on PostgreSQL.

**Four jobs that must stay separate:**

| Job | Input | Database |
|---|---|---|
| Generation (`make`, `check`) | Mapping and last snapshot | None |
| Execution (`apply`, `plan`, `status`) | SQL files and history table | Target |
| Drift detection (later) | Catalog and last snapshot | Target, read-only |
| Synchronization, which alters a database to match the mapping | Mapping and catalog | **Do not build.** It is the silent destructive path the brief wants to avoid |

**PostgreSQL facts that shape the design** (PostgreSQL 18 documentation):

- DDL is transactional, so schema and history commit together. `CREATE INDEX CONCURRENTLY` is the main exception; a failure leaves an [invalid index](https://www.postgresql.org/docs/18/sql-createindex.html).
- `ALTER TABLE` takes an `ACCESS EXCLUSIVE` lock unless [stated otherwise](https://www.postgresql.org/docs/18/sql-altertable.html). `VALIDATE CONSTRAINT` takes a weaker one, which is why the staged forms in 14.2 matter.
- Adding a column with a constant default does not rewrite the table. Adding an identity column does, and so do most type changes.
- `NOT VALID` now also covers `NOT NULL`.
- Session advisory locks do not work through PgBouncer's transaction pooling ([features](https://www.pgbouncer.org/features.html)). The runner needs a direct connection.

## 10. Comparative research

Checked on 2026-12-24 from documentation and source. I did not build or run these projects.

### 10.1 C++ libraries

| Project | Mapping | Schema changes | Lesson for Atlas |
|---|---|---|---|
| [sqlite_orm](https://github.com/fnc12/sqlite_orm) | External, member pointers | `sync_schema` against the live database. It can drop columns, or recreate a table and lose its data; users have reported losses ([967](https://github.com/fnc12/sqlite_orm/issues/967), [1178](https://github.com/fnc12/sqlite_orm/issues/1178)) | Do not copy synchronization |
| [ODB](https://www.codesynthesis.com/products/odb/doc/manual.xhtml#13) | `#pragma db`, which may sit outside the class; a GCC-plugin compiler | **Generates versioned migrations offline** from a changelog file, split into a relaxing step and a tightening step | The closest precedent: a stored schema and expand/contract |
| [Wt::Dbo](https://github.com/emweb/wt) | A `persist()` member template | Creates tables only | |
| [Drogon ORM](https://github.com/drogonframework/drogon) | Classes generated from a live database | None found | Opposite direction |
| [TinyORM](https://github.com/silverqx/TinyORM) | Active Record on Qt | Hand-written; the `tom` tool is compiled into the user's project. No commits since August 2024 | The per-project tool works in C++ |
| [sqlpp23](https://github.com/rbock/sqlpp23) | Tables generated from DDL | None | Not an ORM |
| [sqlgen](https://github.com/munich-data-engineering/sqlgen) | Struct fields, with constraint wrapper types inside the struct | Creates tables; no migrations found | Domain types carry persistence, which Atlas avoids |
| [Lightweight](https://github.com/LASTRADA-Software/Lightweight) | `Field<>` wrappers | Hand-written C++ migrations with checksums | Tests an optional reflection mode in CI beside the normal one |

### 10.2 Reflection-based C++26 libraries

About a dozen exist. Most are experiments by one author.

- **sqlite_orm 1.10, released on 23 December 2026, ships experimental reflection** ([release](https://github.com/fnc12/sqlite_orm/releases/tag/v1.10)). `make_table<Employee>()` derives the columns and needs GCC 16 with `-freflection`. It is additive: the member-pointer mapping stays, and queries still use `&Employee::salary`. That supports this report's position on `col()`. Its constraints are annotations inside the struct, which Atlas's principles rule out.
- **[Storm](https://github.com/shevchenkcoigor/storm)** and **[entityfy](https://github.com/leth4lweap0n/entityfy)** combine reflection with generated migrations. Both annotate the domain struct, and both are pre-release.
- In every C++26 ORM found that generates DDL, constraints are annotations in the domain struct. None uses an external mapping.

### 10.3 Other ecosystems

| Project | Previous schema comes from | Renames | Checksum and lock | Lesson |
|---|---|---|---|---|
| [Django](https://docs.djangoproject.com/en/dev/topics/migrations/) | Replayed operations | Asks | Neither | Best workflow |
| [Alembic](https://alembic.sqlalchemy.org/en/latest/autogenerate.html) (SQLAlchemy) | The live database | Drop and add | No checksum; no lock found | Its result depends on the state of that database |
| [EF Core](https://learn.microsoft.com/en-us/ef/core/managing-schemas/migrations/) | Snapshot file | Drop and add | Locks since version 9 | Runs user code to obtain the model |
| [Prisma](https://github.com/prisma/prisma-engines/blob/main/schema-engine/ARCHITECTURE.md) | SQL run in a scratch database | Not checked | SHA-256; advisory lock | Plain SQL files, no down migrations |
| [Diesel](https://github.com/diesel-rs/diesel/blob/main/diesel_cli/src/migrations/diff_schema.rs) | The live database | Not confirmed | Not checked | Calls its own diff a starting point |
| [SeaORM](https://github.com/SeaQL/sea-orm/blob/master/src/schema/builder.rs) | Live sync; versioned files are hand-written | An attribute in the entity | Not checked | Its sync does not drop tables or columns |
| [Laravel](https://laravel.com/docs/13.x/migrations) | None; hand-written | By hand | No checksum; lock optional | |
| [Laravel Rust](https://github.com/laravel/rust-framework) | None; hand-written | By hand | No lock | **It exists**: an official public beta since 1 December 2026. Schema and history commit in one transaction |
| [Ariga's Atlas](https://atlasgo.io/versioned/diff) | SQL run in a scratch database | Prompt or `renamed_from` | `atlas.sum`; advisory lock | Accepts DDL printed by any program |

### 10.4 What would set Atlas apart

"The first C++ ORM with automatic migrations" would be false: ODB has done it for years. The accurate claim is narrower. I found no C++ library that generates reviewable PostgreSQL migrations offline from an *external* mapping, with *clean* domain structs, and without a separate code generator or external tool. My search covered GitHub and the web, so an obscure project could have been missed.

## 11. Architectural alternatives

Scale: ●●● good, ●● acceptable, ● poor.

| Criterion | A: existing mapping, native migrations | B: inferred names | C: automatic mapping | D: internal reflection | E: external engine | F: hybrid |
|---|---|---|---|---|---|---|
| Fits the architecture | ●●● | ●●● | ●● | ● | ●● | ●●● |
| Implementation cost | ●● | ●●● | ●● | ● | ●●● | ●● |
| Maintenance | ●● | ●●● | ●● | ● | ●●, the cost is someone else's licence and releases | ●● |
| Developer experience | ●●● | ●● | ●●● | no change | ●● | ●●● |
| Compile-time safety | ●●● | ●●● | ●, accidental columns | ●●● | ●● | ●●● |
| Run-time cost | none | none | none | none | none | none |
| Compile time | ●●● | ●● | ● | ● | ●●● | ●●● |
| Compiler portability | ●●● | ●, GCC only | ●, GCC only | ●, GCC only | ●●● | ●●● for the core |
| Production readiness | ●●● once built | ● | ● | ● | ●●● now | ●●● for the core |
| Backward compatible | yes | yes | yes | risky | yes | yes |
| New dependencies | none | none | none | none | a separate tool | none |
| Extensibility | ●●● | ●● | ●● | ●● | ●● | ●●● |
| **Verdict** | **GO** | **CONDITIONAL GO** | **DEFER** | **NO-GO** | **GO as an exit, not as the core** | **GO**, defined as A, then B, with E supported |

### 11.1 Build or integrate?

This is the closest call in the report.

**For integrating.** Ariga's Atlas reads DDL printed by any program, so once `create_schema_sql` exists, an Atlas user gets diffs at once. It handles far more of PostgreSQL than a new engine will for years.

**Against making it the core:**

- It is a separate Go program that needs an empty scratch database, so offline generation is lost.
- Its default binary is proprietary, and features have moved between plans: `migrate lint` left the free plan in [version 0.38](https://github.com/ariga/atlas/releases/tag/v0.38.0). The community build is Apache-2.0 with fewer features.
- Stripe's [pg-schema-diff](https://github.com/stripe/pg-schema-diff) is MIT-licensed, but does not support renames and lists PostgreSQL 14 to 17. Atlas requires libpq 18.
- Neither can be embedded as a C++ library.

**What decides it** is the size of the problem. Atlas can express about eight schema elements (5.2). Diffing those is a bounded job; matching a general engine is not. So build the small one, keep the files plain SQL, and let `create_schema_sql` feed other tools. Anyone who outgrows it can leave without rewriting history.

**When this would be wrong:** if you want views, triggers, partitions or row-level security managed from C++ soon, integrate instead.

**Effect of SQLite and MySQL.** Each database adds its own types, SQL and safety rules, so the plan makes the generator bigger and weakens the case for building. It still holds while the vocabulary stays small. Look at this again in the follow-up spec, before writing a second SQL generator.

## 12. Recommended architecture

1. **Keep `table_t` and `storage_t` as the only metadata.** Do not add a second model at compile time.
2. **Add `describe()`**, which copies that metadata into plain run-time values.
3. **Build migrations on it**, in a separate target: a snapshot plus SQL per migration, an offline `make` and `check`, then a small runner. Keep the part that writes SQL separate from the part that finds the changes, so that other databases can be added.
4. **Grow the mapping vocabulary by need**, starting with composite keys and indexes.
5. **Treat reflection as one optional header** that infers column names from member pointers, once compilers allow.

Sections 13 and 14 give the API and the internal design.

## 13. Proposed public API examples

All examples use the names Atlas has today. Anything marked *proposed* does not exist.

**1. Explicit mapping, unchanged**

```cpp
constexpr auto atlas_mapping(User*) {
    using namespace atlas;
    return make_table<User>("users",
        make_column("id",    &User::id, primary_key(), generated()),
        make_column("name",  &User::name),
        make_column("email", &User::email, unique()));
}
```

**2. Queries, unchanged**

```cpp
co_await db.select<User>().where(atlas::col(&User::email) == "user@example.com").all();
```

**3. Reflection-assisted column** (*proposed*, `#include <atlas/reflect.hpp>`)

```cpp
make_column(&User::email, unique())   // same type and value as make_column("email", &User::email, unique())
```

**4. Automatic mapping** (*proposed, deferred*). It returns an ordinary `table_t`. Constraints stay on columns, as they are now, instead of becoming the parallel table-level form in the brief (`primary_key<^^User::id>()`). The members are template arguments because the set of columns is part of the table's type:

```cpp
constexpr auto atlas_mapping(User*) {
    return atlas::make_table<User>("users", atlas::auto_columns<User>(
        atlas::override_column<&User::id>(atlas::primary_key(), atlas::generated()),
        atlas::ignore<&User::password_draft>()));                                  // not persisted
}
```

**5. Mixing both forms** (*proposed*)

```cpp
return make_table<User>("users",
    make_column(&User::id, primary_key(), generated()),
    make_column("email_address", &User::email, unique()));   // the name differs, so it is explicit
```

**6. External overrides**: `override_column` in example 4, or an explicit `make_column` as in example 5.

**7. Ignoring transient members**: today, leave the member out. With `auto_columns`, use `ignore<&T::m>()`; a member with no PostgreSQL type that is neither mapped nor ignored must fail to compile.

**8. Schema introspection** (*proposed*, `#include <atlas/migrate/describe.hpp>`)

```cpp
constexpr auto schema = atlas::make_schema<User, Post>();
const atlas::migrate::schema described = atlas::migrate::describe(schema);   // plain runtime values
const std::string sql = atlas::migrate::create_schema_sql(described);        // ordered, cycles handled
```

**9. Generating migrations** (*proposed*)

```cmake
atlas_add_migrations(app_migrations
    SCHEMA_HEADER app/schema.hpp        # includes only the mapped structs
    SCHEMA        app::schema
    DIRECTORY     ${CMAKE_CURRENT_SOURCE_DIR}/migrations)
```

```bash
./build/app_migrations make add_user_phone
```

```bash
./build/app_migrations check
```

`check` exits with an error when the mapping has changes without a migration. Neither command needs a database.

**10. Running migrations** (*proposed*)

```bash
./build/app_migrations plan --url "$DATABASE_URL"
```

```bash
./build/app_migrations apply --url "$DATABASE_URL"
```

The other commands are `status` and `sql 0002`.

**11. Data migration** (*proposed*): `make --empty backfill_names` creates a migration with the same snapshot as its parent and an SQL file to fill in.

```sql
-- 0003_backfill_names/up.sql
UPDATE "users" SET "display_name" = "name" WHERE "display_name" IS NULL;
```

**12. Renames** (*proposed*)

```bash
./build/app_migrations make rename_phone --rename users.phone=mobile
```

Without the flag, a dropped and an added column of the same type in one table is ambiguous. A terminal gets a question. A script gets an error that lists the exact flags to pass.

| # | Why it is needed | Additive and compatible | Needs reflection | Shares the implementation | Simpler alternative |
|---|---|---|---|---|---|
| 1, 2 | Exist | Yes | No | It is the implementation | None |
| 3, 5 | Removes a repeated name | Yes | Yes | Yes: calls `make_column` | Keep writing the string |
| 4, 6, 7 | Large tables | Yes | Yes | Yes: returns `table_t` | Example 5 |
| 8 | Base for DDL, diff and drift | Yes | No | Reads `for_each_column` | Fix `create_table_sql` only |
| 9 | Finds missing migrations offline | Yes | No | Uses 8 | Print DDL and feed an external tool |
| 10 | Applies them safely | Yes | No | Uses `pg::connection` | `psql -1 -f up.sql`, or another runner |
| 11 | Schema changes often need data changes | Yes | No | Same file format | Write SQL by hand |
| 12 | A diff cannot see a rename | Yes | No | Uses 9 | Edit the generated SQL |

**Naming conflict.** The brief's commands (`atlas migrate ...`) are already the commands of Ariga's Atlas, whose binary is also called `atlas`. Both are PostgreSQL migration tools, so a user could easily have both installed. A tool built per project avoids the clash, and is needed anyway to reach the compile-time mapping.

## 14. Proposed internal architecture

```
 atlas_mapping(...)  ──►  storage_t  ◄── make_column(name, ptr)       today
                             ▲       ◄── make_column(ptr), name inferred   optional header, later
                             │
          core library       │ describe(): one thin template
 ────────────────────────────┼──────────────────────────────────────────
          atlas::migrate     ▼
     (separate target)   schema  (plain runtime values)
                             │
          ┌──────────────────┼──────────────────┐
          ▼                  ▼                  ▼
      schema.json        diff(old, new)     create_schema_sql
      (snapshot)             │
          ▲                  ▼
          │              operations (in memory) ──► SQL for one database ──► up.sql ──► runner
          └── written with each migration
```

Design decisions:

1. **`describe` is the only template.** It copies the compile-time mapping into plain structs. Diff, ordering, SQL and files are ordinary compiled code, so applications that do not use migrations pay nothing.
2. **A separate CMake target**, `atlas::migrate`. The core library does not link it.
3. **Each project has one database, and the snapshot names it** (`"dialect": "postgresql"`). Types are stored under that database's own canonical names (`double precision`, not `FLOAT8`), so a change of spelling is not a schema change. There is no neutral type system: an application uses one database, so nothing needs translating. `make` and `apply` refuse a snapshot written for another database.
4. **Operations stay in memory.** They exist to order, classify and render changes. They are not a file format, so they can change between releases. They say *what* changed; a separate part for each database decides *how* to write it. Only the PostgreSQL part is built now.
5. **Constraints get explicit names** that match PostgreSQL's defaults (`users_pkey`, `users_email_key`, `posts_user_id_fkey`), so databases created from today's DDL can be adopted.
6. **Generated SQL never uses `IF NOT EXISTS`**, which would hide drift.

### 14.1 Migration files

```
migrations/
  head                     0002_add_user_phone
  0001_initial/            up.sql   schema.json
  0002_add_user_phone/     up.sql   schema.json
```

- `up.sql` is what runs. It can be read in a review, edited, and run by `psql` or another tool.
- `schema.json` is the full schema after the migration, with a `format` version, its `dialect` and the name of its `parent`. The next `make` compares the mapping with the newest snapshot. Only the tool writes it. JSON suits it better than YAML: it reads values strictly, is easy to write identically every time, and needs no new dependency.
- `head` holds the name of the newest migration, so two branches that each add one conflict in Git.

The generator puts a marker between statements:

```sql
ALTER TABLE "users" ADD COLUMN "phone" text;
-- atlas: next
ALTER TABLE "users" RENAME COLUMN "name" TO "full_name";
```

PostgreSQL does not need it, because the whole file runs in one transaction. MySQL will: it commits each schema change at once, so its runner must execute one statement at a time and record its progress. Writing the marker from the first release means no format change later, and no SQL splitter.

| Format | Reviewable | Rebuilds history offline | Hand-written SQL | Needs compiling | Verdict |
|---|---|---|---|---|---|
| C++ files (as Django and EF Core do in their languages) | Yes | Yes, by running them | As strings | Every old migration, forever, against every later API | Reject |
| SQL only | Yes | No: needs a database or a SQL parser | Native | No | Not enough alone |
| JSON, YAML or TOML operations | Moderate: the SQL that will run is not in the file | Yes, by replaying | Needs a second "state" description | No | Considered in detail below; not chosen |
| Own DSL | Yes | Yes | Needs an escape hatch | No | Reject |
| **SQL plus snapshot** | Yes | Yes, by reading | Native | No | **Chosen** |

The cost of a snapshot is that someone can edit `up.sql` until it no longer matches `schema.json`. The CI check in section 16 catches that: apply every migration to an empty database and compare the result with the last snapshot. The comparison must ignore objects the mapping cannot express yet, such as hand-written indexes, or it would fail on valid migrations.

**Why not JSON operations?** This is the strongest alternative, and it was reconsidered once SQLite and MySQL were planned.

| JSON operations give | Why that does not decide it |
|---|---|
| One file that works on several databases | Each application uses one database |
| Progress for each operation, useful on MySQL | The `-- atlas: next` marker gives most of this |
| Renames recorded as renames | The rename is explicit in the generated SQL |
| Automatic reversal of simple operations | Migrations are forward-only; a down file can later be generated by comparing two snapshots in reverse |

They also cost more. Every later Atlas release must read old operations and produce equivalent SQL, the review does not show what will run, and backfills still need raw SQL. The choice should be reopened if one application must run on several databases, or if the runner must analyse each operation, for example to turn it into an online change.

**Branches.** Two branches that both add `0005` conflict on `head` when merged. They also create two snapshots with the same parent, which `check` reports. The later one is deleted and generated again on top of the other. Django's merge migrations work because it replays operations; with snapshots, regenerating is simpler and leaves a linear history.

### 14.2 Diff and safety rules

These rules are for PostgreSQL. Each further database needs its own table.

| Change | Generated | Rule |
|---|---|---|
| New table, nullable column, or column with a default | Yes | |
| New `NOT NULL` column without a default | No | Error that explains the staged path: add nullable, backfill, then set `NOT NULL` |
| Drop a table or column | Only with `--allow-destructive` | The file is marked `-- atlas: destructive`, and `plan` shows it |
| `smallint` → `integer` → `bigint`, `real` → `double precision` | Yes, with a warning | Rewrites the table under an exclusive lock |
| Any other type change | A stub that `apply` refuses until edited | Needs a `USING` expression from a person |
| `DROP NOT NULL`, set or drop a default | Yes | |
| `SET NOT NULL`, new UNIQUE or foreign key | Yes, with a warning | Fails on existing bad data; suggest the staged form |
| Primary key change | A stub | Too dependent on data and on foreign keys |
| Rename | Only with `--rename` or a confirmed prompt | Never guessed |

Order: drop foreign keys, drop other constraints, create tables without foreign keys (sorted by name), alter columns, add constraints, add foreign keys, then drop columns and tables. Adding foreign keys last makes cycles a non-problem and removes the need for a dependency sort.

### 14.3 Runner

This is the PostgreSQL runner. Section 17.1 lists what changes for MySQL and SQLite.

1. Open a dedicated `pg::connection`, not a pool lease (section 5.3).
2. Take a session advisory lock, with a `lock_timeout` for the DDL.
3. Read `atlas_migrations` (`id`, `name`, `checksum`, `applied_at`). Stop if an applied file has changed or if one is missing.
4. For each pending migration: `BEGIN`, run `up.sql`, insert the history row, `COMMIT`. A failure leaves nothing behind.
5. A file that starts with `-- atlas: no-transaction` may hold exactly one statement, such as `CREATE INDEX CONCURRENTLY`. A failure then leaves one known statement to inspect.

PostgreSQL's built-in `sha256()` can compute the checksum, so the runner needs no cryptography dependency. Boost.JSON can read and write snapshots and is part of the Boost that Atlas already requires.

**Rollback: forward-only.** A failed migration already rolls back. Undoing a successful one is a new migration, because a generated "down" cannot restore dropped data. Down files can be added later without changing the format.

**Deployments.** Expand and contract works with the runtime as it is. Atlas's statement cache already re-prepares statements when a schema change invalidates them. The README documents the exceptions: inside a transaction the error is returned, and a value that fits only the new type fails once on each connection.

### 14.4 Reaching the mapping from a command-line tool

| Approach | Verdict | Reason |
|---|---|---|
| Per-project executable from a CMake function | **Recommend** | Compiles only the header with the mapped structs. No parsing, and nothing to keep in step |
| Same commands inside the application | Support through a library call | Useful for deployment images; not the default, because it needs the whole application to build |
| Export during every build | Reject | Slows every build and writes to the source tree |
| Clang tooling over user code | Reject | A second compiler front end to read what the first one already knows |
| build2 target | Reject | Atlas uses CMake only |

When cross-compiling, build the tool for the host. Mappings use fixed-width types and explicit names, so the host result is valid for the target. Deployment needs only the SQL files and any runner.

## 15. Proof-of-concept proposals

None of these has been implemented. Size: **S** is one small pull request's worth of work, **M** a normal one, **L** several. "Any" means the three compilers Atlas supports.

| POC | Hypothesis | Compiler | Dependencies | Existing parts | Strategy | Success criteria | Limits | Size | Risk | Decision it settles |
|---|---|---|---|---|---|---|---|---|---|---|
| 1 Metadata | `for_each_table` and `for_each_column` give a complete schema for what Atlas can express | Any | None | `storage.hpp`, `ddl.hpp` | A `describe()` for one table with every constraint | Every "Yes" row of section 5.2 appears | Only today's vocabulary | S | Low | `describe` as the base |
| 2 Inferred name | `make_column(&T::m)` gives the same `column_t` | GCC 16, `-freflection` | None | `column.hpp` | One overload that calls the existing one | Same type and value; ambiguous matches rejected | Unions | S | Low | Alternative B |
| 3 Shared metadata | Both forms give the same schema | GCC 16 | None | POC 1 and 2 | Describe both and compare | Identical output | | S | Low | No second implementation |
| 4 Query interoperability | `col(&T::m)` works on reflected columns | GCC 16 | None | `test/src/query` | Run the query tests on a reflected mapping | Same SQL and parameters | | S | Low | `col()` needs no change |
| 5 Automatic mapping | Discovery, overrides and `ignore` can produce a `table_t` | GCC 16 | None | POC 2 | Build the column pack from reflected members | Unsupported members fail with their name in the message | Bases, private members | M | Medium | Alternative C |
| 6 Snapshot | The schema has one stable text form | Any | Boost.JSON | POC 1 | Write, read, write | Byte-identical on all three compilers | | S | Low | File format |
| 7 History | Reading a snapshot replaces replaying operations | Any | None | POC 6 | Three migrations, including hand-edited SQL, applied to an empty database | Catalog matches the last snapshot | Needs PostgreSQL to verify | S | Low | Snapshot or replay |
| 8 Diff | About twelve operations cover today's vocabulary | Any | None | POC 6 | Compare pairs of schemas | Applying the operations to the old schema gives the new one | Renames need input | M | Medium | Size of the engine |
| 9 SQL | The generated SQL works on real data | Any | PostgreSQL 18 | `identifier.hpp` | Run each operation on filled tables | Data kept; order holds with foreign key cycles | PostgreSQL only | M | Medium | Safety rules (14.2) |
| 10 Renames | Prompt plus flag is enough | Any | None | POC 8 | Rename; rename with a type change; two candidates | Never a silent drop | | S | Low | Rename policy |
| 11 Compilers | One guarded header isolates reflection | Any | None | `check_invalid_mappings.cmake` | Compile with and without the feature macro | The core builds unchanged everywhere | | S | Low | Header layout |
| 12 Cost | Reflection does not slow compilation noticeably | GCC 16 | None | `test/src/runtime` | 10, 50 and 200 columns, each form, ten runs on an idle machine | Under 10% slower | One compiler | S | Low | Whether C is affordable |

POCs 1, 6, 7 and 8 settle the migration design. Do those first. POCs 2 to 5, 11 and 12 can wait until phase 5.

## 16. Testing strategy

| Concern | Approach | Reuse |
|---|---|---|
| No change to existing behaviour | The current suite passes untouched in every phase; exact-SQL tests are the regression net | `test/src/**` |
| Compile-time safety | Add rejected cases with expected messages | `test/cmake/check_invalid_mappings.cmake` |
| Mapping equivalence, interoperability | Same fixture mapped both ways; compare types, schema and SQL | `test/src/query` fixtures |
| Reflection-free use, compiler compatibility | All current CI jobs keep building without `-freflection`; one extra GCC job turns it on | `ubuntu.yml` |
| Deterministic snapshots | Golden files, checked on GCC and Clang | New |
| Files kept consistent | `check` fails when `head` is not the newest migration, when parents fork, or when dialects are mixed | New |
| Generation, ordering, cycles, renames, destructive guards | Unit tests on pairs of schemas, no database | New |
| Diff correctness | Property test: `apply(old, diff(old, new)) == new` over random schemas | New |
| History matches SQL | Apply every migration to an empty database, introspect, compare with the last snapshot | PostgreSQL service in `ubuntu.yml` |
| Data preservation | Fill tables, migrate, compare rows | `ATLAS_TEST_CONNINFO` pattern |
| Concurrency | Two runners at once: each migration applies once | Pool test patterns |
| Failure recovery | Fail mid-file; kill the connection; check that schema and history still agree | `test/async` |
| Prepared statements across a migration | Migrate between two calls on one connection | `test_execute_prepared.cpp` |
| Drift detection | Change the database by hand and expect a report | Later phase |
| Packaging | The installed consumer builds a migration target | `test/cmake/installed-consumer` |
| Compile time and run time | Opt-in benchmarks, not a CI gate | `benchmark/` |

`macos.yml` sets no database, so tests that need PostgreSQL run only on Linux, as they do now.

## 17. Incremental roadmap

The brief's order is mostly right. I made three changes: start with the DDL defects; stop for a decision after offline generation; and put vocabulary growth (indexes, composite keys) ahead of everything about reflection.

```
 0 DDL fixes ─► 1 Describe ─► 2 Generate ─► [decide] ─► 3 Apply
                    │
                    └────────► 4 Vocabulary (one element at a time)

 5 Reflected columns ─► 6 Automatic mapping        separate track, gated on compilers

 Follow-up: SQLite and MySQL                       own spec, no date (17.1)
```

| | 0 DDL fixes | 1 Describe | 2 Generate | 3 Apply |
|---|---|---|---|---|
| **Objective** | Correct DDL | One runtime schema value | Offline `make` and `check` | Safe execution |
| **Deliverables** | D1 to D6 fixed | `describe`, `create_schema_sql`, snapshot format | Diff, SQL, safety rules, renames, `atlas_add_migrations` | `apply`, `plan`, `status`, `sql`, history table, adopting an existing database |
| **Dependencies, prerequisites** | None | 0 | 1; POCs 6 to 8 | 2 |
| **Components** | `schema/` | New `migrate/` target | `migrate/`, `cmake/` | `migrate/`, `pg::connection` |
| **Compatibility** | Rejects defaults that never worked | Additive | Additive | Additive |
| **Risks** | Low | Getting the model wrong | Wrong diffs, scope growth | Data loss, lock duration |
| **Tests** | Compile-fail and golden SQL | Golden snapshots | Schema pairs, property test | PostgreSQL integration |
| **Acceptance** | Each defect has a test | Same bytes on all compilers | `check` fails when a migration is missing | Two runners apply each migration once |
| **Size** | S | M | L | M |
| **Excluded** | New constraints | Diff | Running anything, down files | Down files, squashing, C++ migrations |

| | 4 Vocabulary | 5 Reflected columns | 6 Automatic mapping |
|---|---|---|---|
| **Objective** | Express real schemas | Drop the repeated name | Map large plain structs |
| **Deliverables** | Composite keys, indexes, foreign key actions, CHECK, expression defaults, each in its own change | `atlas/reflect.hpp`, one overload | `auto_columns`, `ignore` |
| **Dependencies, prerequisites** | 1, for the snapshot | The gate in section 8 | 5; 2, so `check` reveals accidental columns; user demand |
| **Components** | `schema/`, `migrate/`, and CRUD for composite keys | New header only | New header only |
| **Compatibility** | Additive; `make_table` accepts more | Additive | Additive |
| **Risks** | `table_t` is specialised in several headers | Compiler maturity | Accidental persistence |
| **Tests** | Per element | Equivalence | Names in diagnostics |
| **Acceptance** | Each element round-trips through snapshot and database | Query suite passes on reflected mappings | No unmapped member goes unnoticed |
| **Size** | M each | S | M |
| **Excluded** | Computed columns, partitions | Changes to `col()` | Nested structs, relationships, private members, inheritance |

The brief's phase 7, internal reflection work, is dropped as a phase. Section 7.4 explains why. Phases 5 and 6 do not depend on migrations technically, but automatic mapping is much safer once `check` exists.

Squashing, drift detection against a live database, and a zero-downtime linter come after phase 3, and only if people ask for them.

### 17.1 Planned follow-up: SQLite and MySQL

**Status:** planned for the future, with no date. It needs its own spec and is not part of phases 0 to 6. Each application will use one database.

**What the migration work does now to prepare**, all of it small:

- `dialect` in every snapshot;
- the `-- atlas: next` marker between statements;
- finding changes kept separate from writing SQL.

No abstract database interface should be written until a second database is being built. One example is not enough to design it well.

**How the databases differ for migrations:**

| | PostgreSQL | MySQL | SQLite |
|---|---|---|---|
| Schema changes in a transaction | Yes | No. Each one [commits implicitly](https://dev.mysql.com/doc/refman/8.4/en/implicit-commit.html); a single statement is [atomic](https://dev.mysql.com/doc/refman/8.4/en/atomic-ddl.html) with InnoDB | Yes |
| After a failure halfway | Nothing is left behind | Earlier statements stay, so the runner records progress | Nothing is left behind |
| Changing a column | `ALTER TABLE` | `ALTER TABLE` | [Limited](https://sqlite.org/lang_altertable.html): add, drop and rename columns, and `NOT NULL` since 3.53. Other changes rebuild the table, with foreign key checks turned off before the transaction |
| Keeping two runners apart | Advisory lock | [`GET_LOCK()`](https://dev.mysql.com/doc/refman/8.4/en/locking-functions.html), held by the session | [`BEGIN IMMEDIATE`](https://sqlite.org/lang_transaction.html): one writer at a time |
| Checksum | Built-in `sha256()` | To be decided | No built-in function, so the runner must compute it |

On MySQL one gap remains: if the connection drops after a statement runs but before its progress is saved, a person must check that statement.

**Migrations are the smaller part.** The rest of Atlas assumes PostgreSQL:

- **Connections:** libpq throughout. Boost.MySQL is an Asio-based candidate for MySQL. SQLite is an in-process library with blocking calls, so it needs a different approach to async.
- **Values:** `postgres_codec<T>` and PostgreSQL's type names and binary formats.
- **SQL:** `$1` parameters and identifier quoting. CRUD relies on `RETURNING` (`runtime/crud.hpp:123`, `215`, `251`), which SQLite has had [since 3.35](https://sqlite.org/lang_returning.html). To my knowledge MySQL has no equivalent; confirm this in the spec.
- **Errors:** SQLSTATE codes are mapped in `pg/error.hpp:34`.
- **Reach:** the public API uses `pg::` names, and the README presents Atlas as PostgreSQL-first.

**Questions for the spec:** which database comes first; whether each one is a separate CMake target, so that a PostgreSQL user does not link the others; whether PostgreSQL-only features stay available without a common subset; and whether MariaDB is included.

**When to write it:** before the snapshot format is frozen at the end of phase 1, at least far enough to confirm that the format fits all three. The implementation can wait.

## 18. Risk register

| Risk | Likelihood | Impact | Mitigation |
|---|---|---|---|
| The migration engine grows without limit | High | High | Fixed operation list; phase 3 needs a separate decision; exit through plain SQL |
| A generated migration loses data | Medium | High | Rules in 14.2; stubs instead of guesses; tests on filled tables |
| Hand-edited SQL no longer matches its snapshot | Medium | Medium | CI applies all migrations and compares the catalog |
| Parallel branches corrupt history | Medium | High | `head` conflicts in Git; each snapshot names its parent; `check` rejects forks |
| Long locks in production | Medium | High | `lock_timeout`; warnings; staged forms; single-statement non-transactional files |
| Snapshot format changes | Low | Medium | `format` version from the first release |
| Support for three databases spreads one maintainer too thin | High | High | Follow-up with its own spec; one database at a time; nothing abstract before the second one exists |
| PostgreSQL assumptions settle into the migration format | Medium | Medium | `dialect`, statement markers, and SQL writing kept separate from change detection |
| Automatic mapping persists a private or temporary field | High if built | High | Defer; explicit `ignore`; `check` shows the new column |
| Refactoring a member renames a column | High with inferred names | High | Explicit names stay the documented default; unconfirmed renames stop generation |
| Reflection fragments compiler support | Medium | High | One header outside `atlas.hpp`; no public flag |
| GCC reflection bugs | High | Medium | The gate in section 8 |
| Confusion with Ariga's Atlas | High | Medium | No binary named `atlas`; decision 1 |
| Table-level elements disturb code that specialises `table_t` | Medium | Medium | Design first; `crud.hpp`, `validation.hpp`, `codec.hpp` and `ddl.hpp` all depend on its shape |
| One maintainer, two subsystems | High | High | Stop after phase 2 if it is not being used |

The brief's section 9 safeguards are covered above or by these rules: reflection adds one overload and no new syntax, both forms return the same `column_t`, no dependency is added, and each database's types are used openly instead of leaking into a "generic" layer.

## 19. Architectural decisions

| # | Decision | Recommendation |
|---|---|---|
| 1 | What to call the migration tool, given Ariga's `atlas migrate` | A per-project executable; no `atlas` binary |
| 2 | Whether to build the runner (phase 3) or rely on `psql` and existing runners | Decide after phase 2 has been used on a real project |
| 3 | How table-level elements enter `make_table` | Needs its own spec before phase 4 |
| 4 | Whether an enum column defaults to its underlying integer in DDL | Yes, to match the codec |
| 5 | Whether a GCC-only overload is acceptable before Clang supports reflection | No, unless you want it as an experiment |
| 6 | Forward-only migrations | Yes |
| 7 | Whether unnamed constraints in existing databases follow PostgreSQL's default names | Yes, with an override later |
| 8 | Whether the project should describe itself as "reflection-powered" | No; see section 22 |
| 9 | Migration file format | **Decided:** `up.sql` plus `schema.json` per migration, and a `head` file |
| 10 | SQLite and MySQL support | **Decided:** planned for the future, one database per application. Scope and order need a spec (17.1) |

## 20. Features to postpone

- `auto_columns()` and `ignore`.
- `make_column(&T::m)` with an inferred name, until the gate in section 8.
- Enum names stored as text.
- `col<&T::m>()` for compile-time checking of mapped columns.
- Drift detection against a live database, squashing, down files.
- SQLite and MySQL support: planned, as the follow-up in section 17.1.
- Detecting forgotten entity members. Possible today without reflection, if anyone asks.

## 21. Features to reject

- `col<^^T::m>()` and any reflection form of the query DSL.
- `make_column<^^T::m>()`: member pointers give the same result.
- Persistence annotations in domain types.
- Rewriting hydration, CRUD or traversal on reflection.
- Automatic schema synchronization against a live database.
- A database-independent type system, or one migration file meant to run on several databases. Separate SQL generators for each database are planned instead (17.1).
- Migrations as C++ source, as JSON operations, or in a new declarative language.
- Parsing user source with Clang tooling.
- A build2 target.
- Heuristic renames applied without confirmation.

## 22. Final recommendation

| Proposal | Verdict |
|---|---|
| Fix the DDL defects | **GO**, now |
| `describe()` and `create_schema_sql()` | **GO** |
| Offline `make` and `check` | **GO** |
| Migration runner | **CONDITIONAL GO**: decide after phase 2 |
| Composite keys, indexes and other vocabulary | **GO**, one at a time |
| Output usable by external engines | **GO** |
| SQLite and MySQL support | **PLANNED** follow-up, own spec first |
| Inferred column names | **CONDITIONAL GO**: when released compilers other than GCC support it |
| Automatic mapping | **DEFER** |
| Enum names through reflection | **DEFER** |
| Internal reflection rewrite | **NO-GO** |
| Reflection in the query DSL | **NO-GO** |
| Live synchronization | **NO-GO** |

**Build the migrations; let reflection wait.** The brief joins two initiatives of very different value. Migrations fill a real gap, use metadata Atlas already has, and work on every supported compiler. Reflection would save one repeated string per column, on one compiler, behind an experimental flag.

I would also change the identity statement. "Reflection-powered" describes something Atlas would not be under this plan, and sqlite_orm can already say it. A more accurate version:

> A modern C++26 Data Mapper for PostgreSQL, with pure domain models, external declarative mapping, type-safe queries, and versioned migrations generated from the mapping.

It names PostgreSQL because that is what Atlas supports today. Change it when a second database ships, not before.

## Answers to the final questions

1. **Can Atlas benefit substantially from reflection without changing its philosophy?** Not substantially, today. It can benefit modestly, later, without changing anything.
2. **Which APIs should stay unchanged?** All of them. Section 6 proposes only additions and fixes.
3. **Should `col()` stay member-pointer-based?** Yes.
4. **Where would reflection overloads help?** In `make_column`, to infer the name. Later perhaps in enum-to-text conversion.
5. **Can reflection-assisted mapping coexist with the DSL?** Yes, column by column in the same table.
6. **Can both share one implementation?** Yes. The overload calls the existing `make_column` and returns the same type.
7. **Can code without reflection stay first class?** Yes. User code never needs `^^`, even with the optional overload.
8. **Is supporting compilers without reflection viable?** Yes, and cheap, as long as reflection stays in one header. Requiring it would drop Clang and Apple Clang.
9. **Can reflection reduce internal complexity?** No. The current code would have to remain for the other compilers.
10. **Can automatic mapping coexist safely?** Technically yes. Safely only with migrations in place, because a type cannot say "do not persist this".
11. **Can `makemigrations` use the existing metadata?** Yes, for everything Atlas can express now. Renames need input from a person.
12. **Is reflection needed for migrations?** No.
13. **Own engine or an existing one?** Own a small generator, keep plain SQL files, and support external tools through printed DDL.
14. **Which migration representation?** `up.sql` plus a `schema.json` snapshot per migration, and a `head` file. This is now agreed.
15. **What is the smallest useful implementation?** Phases 0 to 2: fixed DDL, `describe`, and an offline `make` and `check`. The SQL can be applied with `psql`.
16. **What would set Atlas apart?** Offline PostgreSQL migrations from an external mapping with clean structs and no code generator, next to its existing async, `std::expected`-based runtime.
17. **What should be done now?** Phase 0, then phase 1.
18. **What should wait for compilers?** Inferred names, automatic mapping, enum names.
19. **What should be rejected?** The list in section 21.
20. **Is it worth its long-term cost?** Phases 0 to 2, yes. Phase 3 probably, once someone uses phase 2. Reflection today, no.

## Method and limits

- **Repository:** read at commit `0be6fa0`. I read the schema, codec, query and CRUD headers closely and the async runtime selectively. I did not run the test suite, because nothing changed.
- **Experiments:** small programs outside the repository, on GCC 16.2.0, Homebrew Clang 23.1.8 and Apple Clang 21. Those that included Atlas headers checked only current behaviour. The reflection programs used stand-in types, so no proof of concept from section 15 has been implemented.
- **PostgreSQL:** the DDL defects and default constraint names were confirmed on PostgreSQL 18.7 in a temporary database, since dropped.
- **External projects:** documentation and source only. The sqlite_orm release, ODB's manual and Clang's status page were checked twice; the rest was read once.
- **Not confirmed:** when C++26 will be published, when Clang will ship reflection, Microsoft's plans, and whether the community build of Ariga's Atlas handles renames.
- **Revision of 24 December 2026:** recorded the migration format and the SQLite and MySQL follow-up. The SQLite facts come from its documentation. MySQL's site refused direct downloads, so its facts come from search extracts of the MySQL 8.4 manual and should be reread when the spec is written. Nothing was tested on either database.
