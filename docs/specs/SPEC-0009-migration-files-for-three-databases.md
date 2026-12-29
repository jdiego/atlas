# SPEC-0009 — Migration Files That Work for PostgreSQL, MySQL and SQLite

**Status:** Approved
**Date:** 2026-12-24
**Areas:** data-mapper, migrations
**Components:** include/atlas/schema
**Related:** SPEC-0004, SPEC-0010, SPEC-0011, SPEC-0015, SPEC-0016
**Supersedes:** None
**Tracking:** None
**Approved-by:** Diego Saraiva

---

**Origin:** sections 14 and 17.1 of the [reflection and migrations study](drafts/2026-12-24-reflection-and-migrations-feasibility.md)

## Context

Atlas supports only PostgreSQL. SQLite and MySQL are planned, with no date, and
each application will use one database. The study chose a file format for
migrations: a folder per migration with `up.sql` and `schema.json`, plus one
`head` file. No migration code exists yet, so the format can still change at no
cost. Once applications commit migrations to their repositories, it cannot.

The three databases differ where it matters to these files:

| | PostgreSQL | MySQL | SQLite |
|---|---|---|---|
| Schema changes in a transaction | Yes | No: each one [commits](https://dev.mysql.com/doc/refman/8.4/en/implicit-commit.html) | Yes |
| Several statements in one call | Yes | [Off unless enabled](https://dev.mysql.com/doc/c-api/8.4/en/c-api-multiple-queries.html) | `sqlite3_exec` runs them all; `sqlite3_prepare_v2` compiles only the first and reports success |
| Change a column's type | `ALTER TABLE` | `ALTER TABLE`, [restating the whole column](https://dev.mysql.com/doc/refman/8.4/en/alter-table.html) | Build a new table, copy the rows, drop the old one, rename |

The format fits all three. This spec fixes the parts of it that depend on the
database, so that adding MySQL or SQLite later does not change files that
already exist.

## Decision

The layout, the snapshot's top-level fields and the statement marker are the same
for every database. The SQL, the type names and the way a runner executes the
file belong to each database.

```
migrations/
  head                     0002_add_user_phone
  0001_initial/            up.sql   schema.json
  0002_add_user_phone/     up.sql   schema.json
```

These rules apply to every Atlas command that reads or writes the files.

### Snapshot rules (`schema.json`)

1. Every snapshot has the top-level fields `format` (an integer), `dialect` and
   `parent` (the folder name of the previous migration, or `null` for the first).
2. `dialect` is `postgresql`, `mysql` or `sqlite`. MariaDB is not `mysql`: if it
   is ever supported, it gets its own value.
3. All snapshots in one `migrations/` directory have the same `dialect`, and it is
   the database that the command was built for. Anything else is an error.
4. Column types are stored as text, under the names the database itself reports: on
   PostgreSQL `double precision`, not the `FLOAT8` that Atlas writes in its DDL.
   SQLite reports a type as it was declared. Atlas does not translate types between
   databases.
5. A snapshot can hold attributes that only its own database has. An attribute that
   is missing means that the element does not have it, either because it is not set
   or because the database does not support it.
6. Each dialect counts its own `format`, starting at 1. Any new field raises it, for
   that dialect only.
7. A release reads every earlier `format` of the dialects it supports. The change that
   raises `format` also says what a missing field means in older snapshots.
8. An unknown `format` or an unknown field is an error. Nothing is skipped silently.

### Statement rules (`up.sql`)

9. The marker is the line `-- atlas: next`. Markers split the file into sections,
   numbered from 1.
10. Markers are found by reading lines, not SQL. A marker inside a string or a
    function body also splits the file.
11. A line is an Atlas instruction if it starts with `--atlas:`, ignoring spaces and
    letter case. It must then match a known instruction exactly, apart from
    whitespace at the end, or the file is refused. So `--atlas: next` is an error, not
    a comment. This spec defines `next`; the spec for the PostgreSQL migrations lists
    the others.
12. Generated SQL has exactly one statement in each section, for every database.
13. If a generated statement would contain a line that rule 11 treats as an
    instruction, for example inside a default value with several lines, generation
    fails and names the column.
14. In a hand-written section, PostgreSQL and SQLite accept several statements, and the
    runner executes all of them. MySQL accepts exactly one.
15. A section with only blank lines and `--` comments is an error when the migration
    is applied. An empty migration, or one that waits for a person to finish it, can
    therefore be generated but not applied.
16. `up.sql` contains no `BEGIN`, `COMMIT` or `ROLLBACK`. The runner controls the
    transaction.
17. A checksum of `up.sql` treats Windows line endings as plain ones, so the same file
    has the same checksum on every system.

### Execution rules

18. PostgreSQL and SQLite run the sections in order and record the migration, all in one
    transaction. A failure leaves nothing behind. PostgreSQL's
    `-- atlas: no-transaction` files, described in the study, are the exception.
19. If the transaction is no longer open after a section, the file broke rule 16. The
    runner stops and reports that the database may be partly changed.
20. MySQL runs one section at a time, with multiple statements disabled on the
    connection, and records each section after it succeeds. A recorded section never
    runs again.
21. On SQLite the runner turns foreign key enforcement off before it opens the
    transaction, and restores it afterwards. `up.sql` cannot do this itself.
22. On SQLite the runner runs `PRAGMA foreign_key_check` before it commits. It rolls
    back if the check fails or returns any row, including rows that were already wrong
    before the migration. A migration that repairs those rows passes.

### Why SQLite needs rules 21 and 22

Changing a column's type on SQLite means dropping the old table. With foreign keys
on, `DROP TABLE` first deletes the table's rows, which triggers `ON DELETE CASCADE`
in other tables. SQLite ignores `PRAGMA foreign_keys` inside a transaction.

A rebuild of `users`, with one row in `posts` that references it, gave:

| Foreign keys turned off | Row in `posts` | `foreign_key_check` |
|---|---|---|
| Before the transaction | Kept | Clean |
| Inside it, as `up.sql` would do | **Deleted, and the migration commits** | Clean |
| Not at all, with `PRAGMA defer_foreign_keys` | **Deleted, and the migration commits** | Clean |

The check cannot find this loss, so rule 21 is what prevents it. Rule 22 covers the
opposite case. With enforcement off, a hand-written `DELETE` does not cascade, so it
can leave rows that reference nothing.

## Non-goals

- **Building anything for MySQL or SQLite.** Connections, value codecs, parameters,
  CRUD and queries need their own spec for each database.
- **Deciding whether Atlas builds a runner.** The study leaves that until generation has
  been used on a real project. The execution rules apply to any runner Atlas builds.
- **An abstract database interface.** It waits until a second database is being
  built.
- **One set of migrations for several databases.** Each application uses one.
- **The remaining fields of the snapshot**, such as how tables and columns are laid
  out. The spec for the PostgreSQL migrations defines them, within rules 1 to 8.

Left open for the spec of the first new database:

- which database comes first;
- whether each database is a separate CMake target;
- whether features that only PostgreSQL has stay available without a common subset;
- whether MariaDB is supported.

Left open for the spec of the database concerned:

- **SQLite:** how a table rebuild treats what the snapshot does not record. In the
  test above, the rebuild dropped a hand-written index and a trigger without an error.
  With a view on the table, it failed.
- **MySQL:**
  - the same question for `MODIFY COLUMN`, which removes every attribute that the
    statement does not repeat;
  - where a run continues after a failure, and whether the failed section can be edited
    first, since that changes the file's checksum;
  - what happens when the connection drops after a section runs but before it is
    recorded;
  - whether a section can depend on a `SET` or a variable from an earlier one, which a
    new connection would not have.

## Acceptance

When Atlas generates PostgreSQL migrations:

- Every generated snapshot has `format`, `"dialect": "postgresql"` and `parent`, and a
  `double` column is stored as `double precision`.
- A snapshot with an unknown `format` or field, a directory that mixes dialects and a
  directory written for another database are each refused. The error names the file and
  the value.
- A generated migration with several statements has a marker between each pair and
  none after the last.
- A file with Windows line endings has the same sections and checksum as the original.
- `-- atlas: nxt` and `--atlas: next` are refused.
- A default value with a line that starts with `-- atlas:` stops generation.

When Atlas runs PostgreSQL migrations:

- A failure in any section leaves the schema and the history unchanged.
- Every statement in a section with several statements runs.
- A migration with a section that has no statement is refused before anything runs.
- A file that contains `COMMIT` is reported as a failure.

When Atlas supports SQLite, the four PostgreSQL runner checks hold there too, and:

- Rebuilding a table keeps the rows that reference it through `ON DELETE CASCADE`.
- A migration that leaves a row referencing nothing is rolled back.

When Atlas supports MySQL:

- After a failure in section 3, sections 1 and 2 are recorded and never run again.
- A section with two statements fails, and neither of them runs.

When either is added, the snapshots and SQL files already written for PostgreSQL work
unchanged.

## Evidence

- **SQLite:** tested on 3.55.0 with temporary databases. The tests covered the marker
  (including a trigger whose body contains semicolons), two tables that reference each
  other, a failure halfway, a `COMMIT` inside a file, and the rebuilds above.
- **PostgreSQL:** tested on 18 with a temporary database: the type names it reports, a
  `COMMIT` inside a file, and a function body cut by a marker, which is a syntax error.
- **MySQL:** taken from extracts of the 8.4 manual, because its site refuses direct
  downloads. Nothing was run on a MySQL server. The spec for MySQL must test rules 14
  and 20 before relying on them.
