# SPEC-0011 — Run PostgreSQL Migrations

**Status:** In delivery
**Date:** 2026-12-25
**Areas:** data-mapper, migrations
**Components:** include/atlas/migrate, src/migrate, include/atlas/pg, src/pg
**Related:** SPEC-0003, SPEC-0009, SPEC-0010
**Supersedes:** None
**Tracking:** jdiego/atlas#65
**Approved-by:** Diego Saraiva

---

**Origin:** section 14.3 and phase 3 of the [reflection and migrations study](drafts/2026-12-24-reflection-and-migrations-feasibility.md)

## Context

`make` writes migrations and `check` validates them ([SPEC-0010](SPEC-0010-generate-postgresql-migrations.md)),
but nothing runs them. A person runs each file with `psql` and has to remember which
ones each database already has. Two deployments can run the same file at once, and a
file edited after it ran goes unnoticed.

[SPEC-0009](SPEC-0009-migration-files-for-three-databases.md) already says how a runner
treats sections, checksums and a broken transaction (rules 14 to 19). It left open
whether Atlas builds one. This spec decides that it does, for PostgreSQL, and defines
the rest: the commands, the history table, locking, and what happens after a failure.

## Decision

The program that `atlas_add_migrations` builds gets four more commands. They connect to
a database; `make` and `check` still do not.

| Command | What it does |
|---|---|
| `apply` | Runs the pending migrations, in order |
| `plan` | Shows what `apply` would run |
| `status` | Lists every migration and whether the database has it |
| `adopt <migration>` | Records migrations as applied without running them |

```bash
./build/app_migrations apply --database "host=localhost dbname=app"
```

Four words have one meaning in this spec. A migration in the directory is *applied* if the
history table says that it finished, and *pending* if the table does not have it. It is
*unfinished* if the table has it but not that it finished (rules 17 and 19). `<migration>` is
the full name of its folder, such as `0002_add_user_phone`.

### Rules: the commands

1. The exit statuses are those of SPEC-0010, rule 2: 0 on success, 1 when there is a problem
   to fix, 2 when the command line is wrong. A `<migration>` that is not in the directory
   is a problem to fix.
2. The four commands have these options:

| Option | Commands | Meaning |
|---|---|---|
| `--database <conninfo>` | All four | A libpq connection string or URI. Without it, libpq uses its own environment variables and password file, as `psql` does |
| `--directory <path>` | All four | Where the migrations are. Without it, the `DIRECTORY` given to CMake, which may not exist on the machine that deploys |
| `--lock-timeout <seconds>` | `apply` | How long a statement waits for a lock on a table (rule 16). A whole number; 0 waits forever. Without it, 10 |
| `--retry <migration>` | `apply` | Runs an unfinished migration again (rule 21) |

3. Before it connects, every command reads the files:
   - a directory that does not exist or has no migrations is an error, unlike for `make`
     and `check`. Otherwise a wrong path would look like a database with nothing to do;
   - the checks of SPEC-0010, rule 32, run on all the files, and problems are reported as
     `check` does. So a step that is not written yet stops every command.

   The commands do not compare the files with the mapping: that is what `check` is for.
4. `apply` and `adopt` print the database, the role and the server before they change
   anything. The role is the `current_user` of a new connection, here called the
   *connection's role*. The connection string or the server can set it to another role than
   the one that logs in.
5. No command prints the connection string, which can hold a password. If libpq cannot parse
   it, the command says only that it is not valid, because libpq's message can quote part
   of the password. Other connection errors are shown as libpq gives them. In a URI, a
   character such as `/` or `@` in a password has to be percent-encoded. If it is not, libpq
   takes part of the password for a host or a port, and its message can show that part.
6. `plan` lists the pending migrations in order. For each one it says if the file has
   `-- atlas: destructive` or `-- atlas: no-transaction`, and repeats its `-- warning:`
   comments.
7. `status` lists every migration as applied, adopted, pending or unfinished, with the time if
   it has one. A deployment can use its exit status to test if a database is ready.
8. `plan` and `status` change nothing in the database, do not create the history table and do
   not wait for the lock of rule 13. If a migration is unfinished and another session has that
   lock, they say that it may still be running.
9. What the database has decides the exit status:

| State | `plan` | `status` | `apply` |
|---|---|---|---|
| Nothing is pending | 0 | 0 | 0, and runs nothing |
| Some are pending | 0 | 1 | 0 if all of them succeed |
| One is unfinished | 1 | 1 | 1, and runs nothing, except with `--retry` |
| The history does not match the files (rule 11) | 1 | 1 | 1, and runs nothing |

### Rules: the history

10. The history is the table `public.atlas_migrations`, always written with its schema. If it
    does not exist or has no rows, nothing has been applied.

| Column | Type | Holds |
|---|---|---|
| `number` | `bigint`, primary key | 2 for `0002_add_user_phone` |
| `name` | `text`, not null | The folder, `0002_add_user_phone` |
| `checksum` | `text`, not null | SHA-256 of `up.sql` in lower-case hexadecimal, after each `\r\n` becomes `\n` |
| `adopted` | `boolean`, not null | Whether `adopt` recorded that it finished |
| `applied_at` | `timestamp with time zone` | When it finished; null while it is unfinished |

Also part of rule 10:

- `apply` and `adopt` create the table if it does not exist, under the lock of rule 13
  and in a transaction of its own. By default, since PostgreSQL 15, only the owner of the
  database can create it.
- `plan` and `status` need `SELECT` on the table. `apply` and `adopt` need `SELECT`,
  `INSERT` and `UPDATE`, and check all three before they run or record anything.
- A role without a privilege that it needs gets an error that names it, not an empty
  history. Atlas grants nothing.
- A table with other columns than these is refused, because a later version of Atlas
  may have written it.
- A table is refused if its owner is not the role of the connection, the owner of the
  database or a superuser. The owner can add a trigger, which runs with the privileges of
  the role that writes in the table.

11. The history must match the files: its numbers go from 1 without gaps, and each row has
    the name and the checksum of the migration with that number. The checksum of an
    unfinished one is not compared, because a person may have to correct its file.
    Otherwise, every command names the first migration that differs, says how, and exits with
    1 without changing anything. An applied migration is never edited: the way out is to
    restore the file, or to make a new migration.
12. A database can be ahead of the files, for example after going back to an older version
    of the application. That is so when every file is in the history and matches it, and
    the history has more rows after them. It is not an error, and nothing is pending. Each
    command names the recorded migrations that are not in the directory. If one of those is
    unfinished, rule 9 applies to it, and only a directory that has it can finish it.

### Rules: running a migration

13. One migration runs at a time in each database. Each one runs on a new connection, which
    first takes a PostgreSQL advisory lock and keeps it until it closes.
    - The lock is taken for the session, with the fixed key 418565087603, which never changes
      between releases.
    - While another runner has it, the command says once that it is waiting, and tries again
      every second with `pg_try_advisory_lock`. It never waits inside the server, and it has
      no transaction open between two tries.
    - Only after it has the lock does the runner read the history and act on it, by rules 9
      to 12. Another runner may have finished the migration in between; then this one goes
      on to the next.
14. Every connection uses UTF-8, and every transaction and statement of `apply` and `adopt` runs
    as `READ COMMITTED` and `READ WRITE`, whatever the defaults of the role or the database are.
    Apart from rules 16 and 19, other defaults stay as they are, as with `psql`. So the
    role's `search_path` decides where a table without a schema is created, and its
    `statement_timeout` can stop a long section. A file can set both.
15. A migration without `-- atlas: no-transaction` runs in one transaction: each section in
    order, then its row in the history, then the commit. The row is written as the
    connection's role, even if the file changed the role.
16. Before the first section of such a migration, the runner sets `lock_timeout` to the value
    of `--lock-timeout`, because a statement that waits for a table also blocks every query
    that comes after it. The file can set another value.
17. The runner looks at the result of every statement, also when a later one in the same
    section fails. If a statement was `BEGIN`, `START TRANSACTION`, `COMMIT`, `ROLLBACK` or
    `PREPARE TRANSACTION`, the file broke SPEC-0009, rule 16, and the run stops after that section.
    - `ROLLBACK TO SAVEPOINT` counts too, because PostgreSQL gives the same answer to it.
    - The message says that the database may be partly changed, as SPEC-0009, rule 19, asks.
    - The runner rolls back what is open and records the migration as unfinished, so that
      the next `apply` does not run it on such a database. If it cannot record that, the message
      says so.
18. A section is sent as it is in the file, with `\n` line endings. It is SQL, not a `psql`
    script: a line such as `\copy` is a syntax error. A `COPY` that reads from the client or
    writes to it is a failure as in rule 22.
19. A migration with `-- atlas: no-transaction` holds exactly one statement, which is an
    exception to SPEC-0009, rule 14: PostgreSQL would run several in one transaction. It runs
    like this:
    1. PostgreSQL parses the section without running it. If that fails, because of the syntax
       or because there is more than one statement, the migration fails and stays pending;
    2. its row is added without `applied_at`, and committed. The migration is now unfinished;
    3. the statement runs outside a transaction, with `lock_timeout`, `statement_timeout` and
       `transaction_timeout` at 0, because an index that is built concurrently and stops half
       way stays behind as an invalid index. Before PostgreSQL 17 there is no
       `transaction_timeout`, and it is not set;
    4. `applied_at` is set, on another connection, while the first one still has the lock.
20. When a migration is unfinished, Atlas cannot know what it left behind. The message says
    so and gives two ways out, after a person has looked at the database:
    - `apply --retry <migration>`, when what it left was removed;
    - `adopt <migration>`, when the person finished it by hand.
21. `--retry` runs the file as it is now, by rule 15 or by rule 19, and then the pending
    migrations after it. Its row gets the new checksum: in the same transaction in rule 15, and in
    step 2 in rule 19. If it fails again, at any step, it stays unfinished and rule 20 applies
    again. If the migration is not unfinished to begin with, that is an error and nothing runs.
22. `apply` stops at the first migration that fails and exits with 1.
    - The migration leaves nothing behind and stays pending, except under rule 17 or after
      step 2 of rule 19, and except for one that `--retry` ran, which stays unfinished. Those
      before it stay applied.
    - The error has the file, the section, the line where the section starts, and
      PostgreSQL's message with its SQLSTATE, detail and hint. An error outside a section
      says what the runner was doing, such as writing the history.
    - If the connection is lost during the commit, the message says that the result is not
      known and that `status` shows it. The tables and the row are committed together, so
      the history is right in both cases.
    - If the migration that fails is the first one, the message also mentions `adopt`,
      because the tables may already exist.

### Rules: adopting a database

23. `adopt <migration>` is for a database whose tables were created in another way, such as
    with `psql` or `create_schema_sql()`. It records the migration and every pending one before
    it as applied, with `adopted` true and the current time, in one transaction and under the
    lock of rule 13.
24. The first of these that is true decides the rest:
    - the named migration is already applied: `adopt` says so, changes nothing and exits with
      0, also if a later one is unfinished;
    - it is unfinished: its row gets the same values as in rule 23, and the checksum of the
      file as it is now;
    - another one is unfinished: `adopt` names it, changes nothing and exits with 1.
25. `adopt` does not compare the tables with the snapshot, and its output says that.

## Non-goals

- **Going back.** Migrations only go forward. Undoing one that was applied is a new
  migration.
- **Comparing the database with the snapshot**, to find drift or to check an adoption.
- **Another name or schema for the history table.** So two applications that each have their
  own migrations cannot share a database: rule 11 refuses the second one. An option can be
  added later.
- **Running only up to a given migration, or skipping one.**
- **Asking for confirmation before a destructive migration.** `make` already needs
  `--allow-destructive`, and `plan` shows it.
- **Running when the application starts.** An application can call `run_command()`, but
  nothing does it by itself.
- **Connections through a pooler in transaction mode.** The lock needs a session.
- **A minimum version of the server.** Atlas is tested with PostgreSQL 18. The commands do not
  refuse another version.
- **MySQL and SQLite.** SPEC-0009, rules 20 to 22, applies when they are built.

## Acceptance

- `apply` on an empty database runs every migration, and a second `apply` runs nothing and
  exits with 0.
- After `apply`, the history has one row for each migration, with the same checksum for a
  file with Windows line endings and for one without.
- Two `apply` commands started together run each migration once, and both exit with 0. This
  also holds when one migration is a `CREATE INDEX CONCURRENTLY` on a table with rows, and
  `status` says meanwhile that it may still be running.
- Each state in rule 9 gives the exit status in its table.
- A directory that does not exist, or that has no migrations, makes every command exit with 1.
- A migration that fails in its second section leaves the application's tables and the
  rows of the history as they were, keeps the migrations before it, and the error names the
  file and the section.
- For a section with `CREATE TABLE …; COMMIT; BEGIN; SELECT 1/0;`, the message says that the
  database may be partly changed, and the next `apply` does not run the migration again.
- A deferred constraint that fails at the commit is a failure, and the migration has no row.
- A `COPY … FROM STDIN` is refused, and the statements after it in the section do not run.
- A `SET search_path` or `SET ROLE` in one migration has no effect on the next one or on who
  writes the history.
- `apply` and `adopt` work for a role whose transactions are read-only or `SERIALIZABLE` by
  default, also with a migration outside a transaction.
- A pending migration that waits for a table longer than the lock timeout fails, and runs in
  the next `apply`.
- A `CREATE INDEX CONCURRENTLY` that fails is unfinished. The next `apply` runs nothing,
  `apply --retry` runs it again also when the file was corrected, a retry that fails leaves
  it unfinished, and `adopt` marks it as applied.
- A file with `-- atlas: no-transaction` and two statements fails, runs neither of them, and
  stays pending.
- An applied file that was edited, renamed or deleted, with a later one still there, makes
  every command exit with 1 and name it.
- With older files than the database, `apply` and `status` exit with 0 and name the
  migrations that are not in the directory.
- `adopt` on a database created by `create_schema_sql()` runs no migration, and `apply` then
  runs only the ones after it.
- `plan` and `status` work for a role that can only read the history, and leave no table
  behind in a database without one.
- A role that cannot create the history table, or that lacks `SELECT`, `INSERT` or `UPDATE`
  on it, gets an error that says so, and no section runs.
- `adopt` gives the result of rule 24 for a migration that is applied, unfinished, or after an
  unfinished one.
- A password appears in no output when the connection string is not valid, when the server
  refuses the connection and when there is no server, if the string is encoded as rule 5
  says.
- `make` and `check` still work with no server available.
- The README explains the four commands, how to start with a database whose migrations were run
  with `psql`, which privileges the role needs, and that a password given with `--database`
  can be seen by other users of the machine.

## Evidence

Tested on PostgreSQL 18 in temporary databases, with `psql`, libpq and `atlas::pg::connection`:

- A runner that waits in `pg_advisory_lock()` while the runner with the lock creates an index
  concurrently gives `deadlock detected` and leaves an invalid index. With one try a second,
  the index is built.
- A lock taken for a session stays after the file commits its transaction, and a lock taken
  for a transaction does not. Another session can see in `pg_locks` that the key is taken.
- libpq gives one result for each statement of a call, with its command tag, also for those
  before one that fails. So a `COMMIT` in the middle is visible. `ROLLBACK TO` has the tag `ROLLBACK`.
- PostgreSQL parses `CREATE INDEX CONCURRENTLY` through `PQprepare` without running it, and
  refuses a text with two statements or a syntax error. It does not notice a missing table.
- `CREATE INDEX CONCURRENTLY` fails if another statement is sent in the same call, and also in a
  read-only transaction. With a `lock_timeout` it can stop and leave an invalid index.
- `exec()` returns success for `COPY … FROM STDIN` and `COPY … TO STDOUT`, so the runner has to
  look at the status of the result. It also returns success for a `COMMIT` that PostgreSQL turned
  into a `ROLLBACK`; only the command tag shows it.
- By default, only the owner of the database can create a table in `public`. `to_regclass()` finds
  a table that the role cannot read, and `information_schema.tables` does not.
- After `SET ROLE`, `RESET ROLE` gives back the role that the connection string set, not the one
  that logged in.
- libpq's message for a connection string that it cannot parse can contain part of the
  password. `PQconninfoParse` finds such a string before connecting, but it accepts a URI with an
  unescaped `/` or `@` in the password.
- A role's `search_path` decides where a table without a schema is created, and its
  `statement_timeout` cancels a long section.
- A `SET` inside a transaction stays after the commit.
