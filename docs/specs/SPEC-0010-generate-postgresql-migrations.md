# SPEC-0010 — Generate PostgreSQL Migrations from the Mapping

**Status:** Delivered
**Date:** 2026-12-24
**Areas:** data-mapper, migrations
**Components:** include/atlas/migrate, src/migrate, include/atlas/schema, cmake, CMakeLists.txt
**Related:** SPEC-0004, SPEC-0009, SPEC-0011, SPEC-0013, SPEC-0016
**Supersedes:** None
**Tracking:** jdiego/atlas#52
**Approved-by:** Diego Saraiva

---

**Origin:** sections 9, 13, 14 and 17 (phases 1 and 2) of the [reflection and migrations study](drafts/2026-12-24-reflection-and-migrations-feasibility.md)

## Context

A mapping describes every table of an application, and Atlas can create those
tables. It cannot change them later: when a mapping changes, someone writes the
`ALTER TABLE` by hand, and nothing notices if they forget.

[SPEC-0009](SPEC-0009-migration-files-for-three-databases.md) fixed the files
that hold a migration. This spec covers what produces them for PostgreSQL: the rest
of the snapshot, how Atlas finds what changed, and the SQL it writes.

## Decision

Each project builds a small program from its own mapping. `make` compares the
mapping with the newest snapshot and writes the next migration. `check` fails when
the mapping has a change without a migration, so CI can catch it. Neither connects
to a database.

```cmake
atlas_add_migrations(app_migrations
    SCHEMA_HEADER app/schema.hpp        # includes only the mapped structs
    SCHEMA        app::schema           # a constexpr result of make_schema or make_storage
    DIRECTORY     ${CMAKE_CURRENT_SOURCE_DIR}/migrations)
```

```bash
./build/app_migrations make add_user_phone
```

```bash
./build/app_migrations check
```

### Rules: the tool

1. `atlas_add_migrations` builds an executable with the name the project gives it.
   Atlas installs no program of its own, because Ariga's Atlas already has an `atlas`
   command.
2. The commands are `make <name>` and `check`. The exit status is 0 on success, 1 when
   there is a problem to fix, and 2 when the command line is wrong.
3. The code is a separate CMake target, `atlas::migrate`. An application that links only
   `atlas::atlas` does not get it.
4. An application can run the same commands through a function in `atlas::migrate`.

### Rules: describing the mapping

5. `atlas::migrate::describe(storage)` returns the schema as ordinary runtime values, or
   an error. It does not throw. It is the only part that is a template over the mapping.
6. It is an error if:
   - the mapping fails a check that `mapping_of()` makes at compile time, such as two
     primary keys or a foreign key of another type, because `make_storage()` skips them;
   - two entities map to the same table;
   - a foreign key references a column that is neither a primary key nor unique;
   - a schema, table or column name is empty, is longer than 63 bytes, which PostgreSQL
     would cut, or contains a control character;
   - a default cannot be written, or any text is not valid UTF-8.

   What `create_schema_sql()` refuses to compile, `describe()` refuses to compile too:
   `generated()` without a default on a column that is not a 16, 32 or 64-bit integer, a
   foreign key to an entity that is not in the storage, an enum with its own
   `postgres_codec` but not its own `pg_type`, and an enum with neither a fixed underlying
   type nor its own `postgres_codec`.
7. `unique()` on a primary key is left out, as PostgreSQL does.
8. A type written in one of these ways is stored under the name that PostgreSQL reports.
   Letter case, repeated spaces and spaces around parentheses, commas and brackets do not
   matter when Atlas looks a type up here: `DECIMAL(10, 2)` is `numeric(10,2)`. The
   lengths and precisions in parentheses are kept, and so is `[]` for an array.

| Written as | Stored as |
|---|---|
| `INT2`, `SMALLINT` | `smallint` |
| `INT`, `INT4`, `INTEGER` | `integer` |
| `INT8`, `BIGINT` | `bigint` |
| `FLOAT4`, `REAL` | `real` |
| `FLOAT8`, `FLOAT`, `DOUBLE PRECISION` | `double precision` |
| `BOOL`, `BOOLEAN` | `boolean` |
| `TIMESTAMPTZ`, `TIMESTAMPTZ(3)` | `timestamp with time zone`, `timestamp(3) with time zone` |
| `TIMESTAMP`, `TIMESTAMP(3)` | `timestamp without time zone`, `timestamp(3) without time zone` |
| `VARCHAR`, `VARCHAR(80)` | `character varying`, `character varying(80)` |
| `CHAR`, `CHAR(3)` | `character(1)`, `character(3)` |
| `DECIMAL`, `DECIMAL(10)`, `DECIMAL(10,2)`, or `NUMERIC` | `numeric`, `numeric(10,0)`, `numeric(10,2)` |
| `TEXT`, `BYTEA`, `UUID`, `DATE`, `JSON`, `JSONB` | the same, in lower case |

9. Any other type is stored exactly as its `pg_type` spells it. The author of that
   `pg_type` must use the name that PostgreSQL reports, as SPEC-0009, rule 4, requires,
   because Atlas cannot ask PostgreSQL. The documentation says so. Stored names are
   compared exactly.

### Rules: the snapshot

10. This is `format` 1 of the `postgresql` dialect:

```json
{
  "format": 1,
  "dialect": "postgresql",
  "parent": "0001_initial",
  "tables": [
    {
      "schema": "app",
      "name": "posts",
      "columns": [
        { "name": "id", "type": "bigint", "not_null": true, "identity": "by default" },
        { "name": "title", "type": "text", "not_null": true, "default": "'untitled'" },
        { "name": "user_id", "type": "bigint" }
      ],
      "primary_key": { "name": "posts_pkey", "columns": ["id"] },
      "unique": [
        { "name": "posts_title_key", "columns": ["title"] }
      ],
      "foreign_keys": [
        {
          "name": "posts_user_id_fkey",
          "columns": ["user_id"],
          "references": { "schema": "app", "table": "users", "columns": ["id"] }
        }
      ]
    }
  ]
}
```

11. A field that does not apply is left out: `schema` for a table without one, `not_null`
    when a column is nullable, `identity`, `default`, `primary_key`, and empty `unique`
    and `foreign_keys` lists. `default` holds the SQL literal that the DDL generator
    writes. A column with `generated()` and a default has `default` and no `identity`.
    `tables` and `columns` are always there: `"tables": []` is a schema without tables.
12. Constraints list their columns, although a mapping can only give one today. Adding
    composite keys then needs no new `format`.
13. Tables are sorted by schema and name, comparing bytes. Columns, unique constraints and
    foreign keys follow the order of the mapping.
14. The same schema gives the same bytes on every supported compiler, in the layout above,
    with `\n` line endings and one at the end of the file.
    - In a string, only what JSON requires is escaped: `"`, `\`, and the characters below
      U+0020. Those are `\b`, `\f`, `\n`, `\r` and `\t`, or `\u001f` with lower-case
      digits. Everything else is written as UTF-8.
    - Reading is less strict than writing. Spacing, line endings and the order of fields
      and tables do not matter, and `"not_null": false` or an empty `unique` or
      `foreign_keys` means the same as leaving the field out. A field that appears twice is
      an error, because one of the two would be skipped.

### Rules: `make`

15. `make` first runs the checks of rule 32 on the existing files, and stops if one fails. A
    directory that does not exist, or that has no migrations and no `head`, is an empty
    history and passes.
16. The new folder is `NNNN_<name>`: the previous number plus one, with at least four
    digits, starting at `0001`. A name has only lower-case letters, digits and
    underscores.
17. If nothing changed, `make` says so, writes nothing and exits with 0.
18. `head` is written last. If `make` is interrupted, `check` reports the unfinished
    folder.
19. `--rename-table <old>=<new>` and `--rename-column <table>.<old>=<new>` declare a rename,
    and can be repeated. Table renames are applied first, so `<table>` is the table's new
    name. The old name must be in the snapshot and not in the mapping, and the new name in
    the mapping and not in the snapshot. A table cannot move to another schema this way.
20. Dropping a table or a column needs `--allow-destructive`. Without it, `make` writes
    nothing and lists every drop. If the same table gains a column of the same type, or the
    same schema gains a table with the same columns, the message shows the rename option to
    use instead.
21. `--empty` is for data changes. It needs a mapping without changes, and writes a file with
    one step by hand. The new snapshot has the same tables as the last one.
22. `--manual` is for changes that Atlas cannot write, or that a person wants to write. It
    needs a mapping with changes. The file has one step by hand that lists every change,
    and the snapshot holds the current mapping. Rule 20 still applies.
23. When the new file has steps by hand, `make` says how many and exits with 0. `check` then
    fails until they are written.

### Rules: `up.sql`

24. These are the known instructions that SPEC-0009, rule 11, refers to:

| Instruction | Where | Meaning |
|---|---|---|
| `-- atlas: next` | Between sections | Starts the next section |
| `-- atlas: destructive` | Before the first statement | The file drops a table or a column |
| `-- atlas: no-transaction` | Before the first statement | The file has exactly one section, which runs outside a transaction. `make` never writes it |
| `-- atlas: todo` | In a section | A person has to write this section |

25. Statements that can fail on existing data, or that rewrite the table, have a comment
    above them that starts with `-- warning:` and says why. `make` prints it too. In any
    comment that Atlas writes, a line break inside a value becomes a space.
26. A step by hand is a section with `-- atlas: todo`, a comment that says what to do, and a
    statement that always fails. A tool that knows nothing about Atlas then stops there
    instead of skipping the step. The person replaces the section, with as many sections as
    needed:

```sql
-- atlas: todo
-- Change users.age from text to integer. It has a default: '0'.
SELECT 'this step is not written yet'::integer;
```

27. The changes are written as follows. Nothing else is generated.

| Change | Written as |
|---|---|
| New table | `CREATE TABLE`, with the primary key and unique constraints named |
| New column: nullable, with a default, or identity | `ADD COLUMN`. Warning for identity, which rewrites the table |
| New `NOT NULL` column without a default | `ADD COLUMN` as nullable; a step by hand to fill it; `SET NOT NULL` |
| `smallint` to `integer` or `bigint`, `integer` to `bigint`, `real` to `double precision` | `ALTER COLUMN … TYPE`, with a warning |
| Column becomes nullable; default set, changed or removed | `ALTER COLUMN` |
| Column becomes `NOT NULL` | `SET NOT NULL`, with a warning |
| Identity removed | `DROP IDENTITY` |
| Unique constraint or foreign key added | `ADD CONSTRAINT`, with a warning unless the table is new |
| Unique constraint or foreign key removed | `DROP CONSTRAINT` |
| Table or column renamed | `RENAME`. Constraints keep their names, as in PostgreSQL |
| Table or column dropped | `DROP`, under rule 20 |
| Order of columns or entities changed | Nothing: it is not a change |
| Any other type change; identity added to an existing column; primary key added, removed or changed | The step by hand of rule 28 |

28. A migration has at most one step for the changes in the last row, because they can depend
    on each other. An existing column is *by hand* if its type changes in another way than
    the table allows, if it gains an identity, or if it is in the old or the new primary key
    and that key changes. These changes go in the step, and Atlas does not write them
    anywhere else:
    - every change to a column that is by hand, including dropping it;
    - removing a unique constraint from such a column;
    - the change of the primary key.

    Foreign keys are never part of it: those that change are dropped before the step and
    added after it. New unique constraints are added after it too.

    The step's comment lists its changes. It also lists the unchanged defaults, unique constraints and
    foreign keys on those columns or that reference them, because PostgreSQL can refuse the
    change until they are dropped.
29. The order in the file is:
    1. rename tables, then columns;
    2. drop foreign keys, including all those of tables that are dropped;
    3. drop unique constraints, including those on columns that are dropped, unless rule 28
       puts them in the step by hand;
    4. create tables, without foreign keys;
    5. add columns, each with its step by hand and `SET NOT NULL` if it needs them;
    6. change columns, each in this order: remove the identity, remove a default that
       changes, change the type, change nullability, set the new default;
    7. the step by hand of rule 28;
    8. add unique constraints;
    9. add foreign keys;
    10. drop columns, then tables.
30. A constraint that already exists keeps the name in the snapshot. A new one gets the name
    PostgreSQL would choose: `users_pkey`, `users_email_key` or `posts_user_id_fkey`, cut to
    63 bytes in the same way. If the name is taken in that schema, it gets the first free
    number: `users_email_key1`.
    - For a primary key or unique constraint, a name is taken by any table or constraint.
      For a foreign key, only by a constraint.
    - Names in the old and in the new schema both count.
    - A primary key that moves to other columns is the same constraint, and keeps its name.
    - Numbers are given table by table in the order of rule 13: first every primary key and
      unique constraint, then every foreign key.

    Names of sequences are not tracked. If a new table has the name of an existing sequence,
    PostgreSQL refuses the migration.

### Rules: `check`

31. With no migrations, `check` passes only if the mapping has no tables.
32. `check` fails, and names the file and the problem, if:
    - a snapshot breaks rules 1 to 8 of SPEC-0009, or `up.sql` breaks its rules 9 to 11 or
      15;
    - the first word of a section, after blank lines and comments, is `BEGIN`, `START`,
      `COMMIT`, `END`, `ROLLBACK` or `ABORT`. Atlas does not parse the rest of the SQL, so a
      runner still needs SPEC-0009, rule 19;
    - an instruction is in the wrong place, or a file with `-- atlas: no-transaction` has
      more than one section;
    - a folder has no `up.sql` or `schema.json`, or a folder's name does not follow rule 16;
    - the snapshots are not one chain: two have the same parent, a parent is missing, or the
      numbers do not follow each other;
    - `head` is missing or is not the newest migration;
    - a file still has a `-- atlas: todo` instruction.
33. If those pass, `check` compares the mapping with the newest snapshot. If they differ, it
    lists the changes and fails.

## Non-goals

- **Running migrations.** There is no `apply`, history table, lock or checksum yet, and no
  way to adopt an existing database. The study leaves the runner until this part has been
  used on a real project. Until then, `psql` can run each file:
  `psql -v ON_ERROR_STOP=1 -1 -f migrations/0001_initial/up.sql`. A file with
  `-- atlas: no-transaction` runs without `-1`.
- **The checksum in SPEC-0009, rule 17.** Only a runner uses it, so the part of SPEC-0009's
  acceptance about equal checksums is met when the runner is built. The part about equal
  sections is met here.
- **Reading a live database**, to generate from it or to find drift.
- **Asking questions in the terminal.** Renames and drops are given as options, so a person
  and a script use `make` in the same way.
- **New things in the mapping:** composite keys, indexes, `CHECK`, foreign key actions and
  expression defaults. Each needs its own spec. Until then they are written by hand in
  `up.sql`, and the snapshot does not record them.
- **Creating schemas and extensions.** `make` does not write `CREATE SCHEMA`. A person adds
  it to the first migration that needs it.
- **Down migrations, merging old migrations, and lock-free variants** such as `NOT VALID`.
- **MySQL and SQLite.**

## Acceptance

- For the same mapping, the snapshot has the same bytes with GCC and with Clang.
- Applying every generated migration to an empty PostgreSQL database gives the tables,
  columns, types, defaults and constraint names of the newest snapshot. This holds for two
  tables that reference each other.
- A database created with `create_schema_sql()` has the same constraint names as the first
  migration, unless a number was added: PostgreSQL adds it in the order of creation.
- Each row of the table in rule 27 has a test that runs the migration on a table with rows.
  The rows are kept, except in what was dropped.
- These combinations also run: a renamed column that changes type; a column that loses its
  identity, changes type and becomes nullable; two dropped tables that reference each other;
  a dropped column with a unique constraint or a foreign key; a new table and a new foreign
  key to it.
- A unique column that becomes the primary key, while an unchanged foreign key references it,
  gives one step by hand that names that foreign key, and no other statement for it.
- `make` right after `make` writes nothing.
- `check` succeeds after `make` when no step by hand is left, and fails after the mapping
  changes.
- `--empty` is refused when the mapping has changes, and `--manual` when it has none.
- A storage built with `make_storage()` that has two primary keys, or two columns with one
  name, is refused.
- `check` fails for two migrations with the same parent, a wrong `head`, a missing file, a
  section that starts with `COMMIT` and a step not written yet.
- A dropped column without `--allow-destructive` writes nothing, and the message suggests a
  rename when there is a candidate.
- A renamed column keeps its data and its constraint names. Adding a new unique column with
  the old name then gets a different constraint name.
- `psql` stops at a step not written yet and leaves the database unchanged.
- An installed Atlas can build a migration program, and a program that links only
  `atlas::atlas` still builds without `atlas::migrate`.
- `make` and `check` work with no PostgreSQL server available.

## Evidence

Tested on PostgreSQL 18 in temporary databases:

- the type names in rule 8;
- constraint names: the defaults, long names, the added number, and that a rename keeps
  them;
- widening an identity column, which also widens its sequence, and a foreign key to it;
- adding an identity to a table with rows, where the next insert fails with a duplicate key;
- a `todo` section run with `psql -1`, which stops and leaves nothing behind;
- the combinations in the acceptance section and the order in rule 29, with SQL written by
  hand, since the generator does not exist yet.
