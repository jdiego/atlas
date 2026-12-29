# SPEC-0016 — Use Atlas with SQLite

**Status:** In delivery
**Date:** 2026-12-29
**Areas:** data-mapper, queries, async-runtime, build
**Components:** include/atlas/runtime, include/atlas/query, include/atlas/schema, include/atlas/postgres, include/atlas/pg, CMakeLists.txt, cmake, .github/workflows, README.md
**Related:** SPEC-0002, SPEC-0004, SPEC-0005, SPEC-0006, SPEC-0007, SPEC-0008, SPEC-0009, SPEC-0010, SPEC-0012, SPEC-0013, SPEC-0014, SPEC-0015
**Supersedes:** None
**Tracking:** jdiego/atlas#117
**Approved-by:** Diego Saraiva

---

**Origin:** requested by Diego Saraiva on 2026-12-28. It is the follow-up in section 17.1 of the [reflection and migrations study](drafts/2026-12-24-reflection-and-migrations-feasibility.md).

## Context

Many applications keep their data in a local file: desktop applications with a graphical
interface, mobile applications, command-line tools and small services. Their users should not
have to install PostgreSQL, and on a phone they cannot. Atlas runs only on PostgreSQL, so
these applications cannot use its mappings and typed queries. SQLite and PostgreSQL are the
two databases that Atlas needs. MySQL is no longer planned.

The specs for PostgreSQL are delivered, and most of Atlas does not depend on the driver.
Generated `INSERT`, `SELECT`, `UPDATE` and `DELETE` statements already run on SQLite, and
the headers compile for iOS without libpq. But some queries that are valid on both
databases give a different answer on SQLite, and no error (see [Evidence](#evidence)). So a
new driver is not enough.

## Decision

An application chooses its database by the types it uses, at compile time. Entities,
mappings and queries are written the same way for both. Atlas gets a SQLite driver with a
synchronous and an asynchronous session.

```cpp
#include <atlas/sqlite.hpp>

auto opened = atlas::sqlite::database::open({.path = path});
if (!opened) {
    return std::unexpected(opened.error());
}
atlas::sqlite::session db{*opened};

auto adults = db.select<app::User>()               // atlas::expected<std::vector<app::User>>
                  .where(atlas::col(&app::User::age) >= 18)
                  .all();
```

The asynchronous session keeps a window or a server responsive during a slow query: SQLite
runs in a thread of its own, and the caller awaits the result. It has the same operations. A
transaction is a function that runs as a whole in that thread:

```cpp
#include <atlas/sqlite_async.hpp>

atlas::sqlite::async_session db{database};         // an atlas::sqlite::async_database
auto adults = co_await db.select<app::User>().where(atlas::col(&app::User::age) >= 18).all();

auto renamed = co_await db.transaction([](auto &tx) -> atlas::expected<void> {
    auto user = tx.template get<app::User>(42);    // the synchronous operations
    if (!user) {
        return std::unexpected(user.error());      // an error rolls back
    }
    user->name = "Diego";
    return tx.update(*user);                       // success commits
});
```

### Rules: choosing the database

1. PostgreSQL applications do not change. Every name, statement, parameter and error of
   the README's API stays as it is, and `atlas::session` is still the PostgreSQL session.
2. One `atlas_mapping` serves both databases, and one program can use both. A header with
   shared entities includes `atlas/core.hpp`, which has the mappings and the queries and
   needs neither database.
3. Something that SQLite does not support does not compile when it is used with SQLite. The
   message names the column type or the feature. A check that depends on the database, such
   as whether `like()` is used on a text column, asks the database that the query is for.
4. The typed operations are still written once (SPEC-0014, rule 8). The PostgreSQL session
   and the two SQLite sessions share them.
5. `to_command(schema)` still writes PostgreSQL. `to_command<atlas::sqlite::backend>(schema)`
   writes SQLite, with its typed parameters. In a build without PostgreSQL, only the second
   form exists.

### Rules: building

6. There are four libraries, and none of the last three needs `atlas::atlas`:

| Library | Has | Needs |
|---|---|---|
| `atlas::atlas` | PostgreSQL, as today | `atlas::core`, libpq, Boost |
| `atlas::core` | The mappings, the queries and what both databases share | Nothing |
| `atlas::sqlite` | SQLite and the synchronous session | `atlas::core`, SQLite |
| `atlas::sqlite_async` | The asynchronous session | `atlas::sqlite`, Boost |

7. Three options choose what is built: `ATLAS_BUILD_POSTGRESQL`, on by default, and
   `ATLAS_BUILD_SQLITE` and `ATLAS_BUILD_SQLITE_ASYNC`, off by default. Neither building Atlas
   nor using the installed package looks for something that the chosen libraries do not need:
   without PostgreSQL there is no libpq and no pkg-config, and without the asynchronous
   session either there is no Boost. `atlas/atlas.hpp` is installed only with PostgreSQL, and
   `atlas::migrate` needs it.
8. `atlas/sqlite.hpp` has the synchronous session, and `atlas/sqlite_async.hpp` adds the
   asynchronous one. No public header includes `sqlite3.h`, as none includes `libpq-fe.h`.
9. Atlas does not ship SQLite. It links the target `SQLite3::SQLite3` or `SQLite::SQLite3` if
   the project has one, or else the SQLite that CMake finds. Windows has none that CMake
   finds, so an application provides its own. The README recommends the same for applications
   that are distributed to Linux users, because of rule 10.
10. SQLite 3.38 is the oldest version. `open()` checks the version it runs with, and
    returns `errc::invalid_state`, with both versions in the message, if it is older.
11. Both SQLite sessions support these platforms, with a compiler that has what SPEC-0008 asks
    for. PostgreSQL support does not change, and stays on Linux and macOS.

| Platform | In CI |
|---|---|
| Linux and macOS | Builds and runs the tests |
| Windows on x64, with Clang and Microsoft's standard library (`x86_64-pc-windows-msvc`) | Builds and runs the tests |
| iOS 16.3 or newer, on arm64 | Compiles |

12. On Windows the libraries are static. Atlas does not mark what a DLL would export.

### Rules: values

13. Values are sent and read with their SQLite type, never as text that SQLite has to
    convert. These are the types without a codec of the application:

| C++ type | Column | Stored as |
|---|---|---|
| `bool` | `INTEGER` | 0 or 1 |
| Integers of 8 to 64 bits, signed or not | `INTEGER` | The number |
| `float`, `double` | `REAL` | The number |
| `std::string` | `TEXT` | UTF-8 |
| `std::vector<std::uint8_t>` | `BLOB` | The bytes |
| `atlas::uuid` | `BLOB` | Its 16 bytes |
| `std::chrono::system_clock::time_point` | `INTEGER` | Microseconds since 1970-01-01 UTC, for the years 1 to 9999 |
| An enum | `INTEGER` | Its underlying integer |

14. `atlas::uuid` is a new name for `atlas::pg_uuid`, which stays. As with the names of
    SPEC-0015, code with `using namespace atlas;` that takes `uuid` from another namespace too
    has to write the namespace. The README and the pull request say so.
15. `atlas::sqlite_codec<T>` converts a value, and `atlas::sqlite_type<T>` names its column
    type. An application specializes them for its own types, as it does with
    `postgres_codec` and `pg_type`. A type that has only the PostgreSQL ones does not
    compile with SQLite. That includes an enum, so one that is stored as text on PostgreSQL
    is never stored as an integer on SQLite by mistake.
16. Writing one of these returns `errc::invalid_argument`:
    - `NaN`, because SQLite would store NULL. Infinity is stored;
    - an integer above the signed 64-bit range;
    - a time outside the years 1 to 9999;
    - text with a NUL byte or that is not valid UTF-8, which PostgreSQL refuses too.
17. Reading a value of another SQLite type, or one that does not fit in the C++ type,
    returns `errc::decoding_failure`. One exception: a floating-point member also reads an
    integer.

### Rules: tables

18. `create_table_sql` and `create_schema_sql` get a SQLite form, chosen as in rule 5. Its
    tables are [`STRICT`](https://sqlite.org/stricttables.html), so SQLite refuses a value of
    the wrong type.
19. A `generated()` primary key without a default is `INTEGER PRIMARY KEY AUTOINCREMENT`. As
    on PostgreSQL, the key of a deleted row is not used again. These do not compile:
    - a `generated()` column without a default that is not the primary key;
    - an integer primary key with a `default_value()`, because SQLite ignores that default.
20. Foreign keys are part of `CREATE TABLE`, because SQLite cannot add them later. Tables
    can still be registered in any order and reference each other.
21. The two functions of rule 18 throw `std::invalid_argument`, as they do for other mistakes
    in a mapping, for:
    - a table name with a schema, such as `app.users`. A query on it returns
      `errc::mapping_failure`;
    - two tables, or two columns of a table, whose names differ only in upper and lower case.
      SQLite takes them for the same name, even between quotes;
    - a foreign key to a column that is neither a primary key nor `unique()`. SQLite would
      create the table and then refuse every row.

### Rules: queries

22. A query gives the same rows on both databases, in the same order where `order_by()`
    decides it. The exceptions are in rule 29.
23. A name that the database does not have is always an error. By default, SQLite reads an
    unknown name between double quotes as text. A `DELETE` whose filter names a missing
    column could then remove every row.
24. `like()` distinguishes upper and lower case, and a backslash escapes the next character.
25. NULL sorts after every other value, and before them with `desc()`.
26. In a query that has `group_by()`, or an aggregate in `select()`, `having()` or
    `order_by()`, a column outside an aggregate must be grouped, or be of a table whose
    primary key is grouped. Otherwise the query returns `errc::grouping_error`. Atlas checks
    this itself before it runs the query, because SQLite would return the value of any row.
27. `offset()` works without `limit()`.
28. `in()` accepts every type that a column can have, with the same treatment of NULL and of
    an empty list as on PostgreSQL. A list that is too long for one statement returns
    `errc::invalid_argument`.
29. These differ from PostgreSQL, and the README says so:
    - text is compared and sorted by its UTF-8 bytes. On PostgreSQL the order depends on the
      collation of the database;
    - `sum` and `avg` use SQLite's 64-bit floating-point arithmetic. The last digits can
      differ, also in `having()`. A `sum` that is too large is infinity and not an error, and
      one of infinity and minus infinity is NULL;
    - an integer `sum` beyond 64 bits returns `errc::decoding_failure` even when it is only in
      `having()` or `order_by()`. SQLite itself fails here, so rule 41 applies.

### Rules: the connection

30. `open()` takes a `std::filesystem::path` and these settings. The path `:memory:` gives a
    database that disappears when it is closed.

| Setting | Default |
|---|---|
| Mode: create the file if it does not exist, require it, or only read | Create |
| Journal: WAL, rollback, or keep what the file has | WAL |
| How long to wait for a lock of another connection | 5 seconds |
| How many prepared statements to keep | 128 |

31. Every connection enforces foreign keys, unless the application turns them off with the
    option of rule 44 or with its own SQL.
32. With [WAL](https://sqlite.org/wal.html), another connection can read during a write. The
    README says when to choose another journal: WAL does not work on a network drive, and the
    database is up to three files while it is open, so a copy of the main file alone can miss
    data. That matters for a document that the user copies or moves. It also shows how to
    make a safe copy, with `VACUUM INTO`. If the journal cannot change because another
    connection has the file open, `open()` returns `errc::database_busy`. The setting has no
    effect on `:memory:`.
33. In the read-only mode Atlas changes nothing in the file, WAL included. A file that is
    part of an application can so be read, if it was not left in WAL mode.
34. A `database` and an `async_database` have one connection each. An application can open
    several on the same file, also in other threads and processes, for example to read
    during a long write. Each one follows the rules of this spec on its own.
35. `open()` returns `errc::invalid_state` if SQLite was built without support for threads.

### Rules: SQL that the application writes

36. `execute()` runs one statement with typed parameters, matched by position, and returns
    its rows. `execute_script()` runs several statements without parameters, and stops at the
    first that fails. More than one statement in `execute()`, or another number of parameters
    than the statement has, returns `errc::invalid_argument` and runs nothing.
37. Both exist on the two database types and on a session's transaction. This is how an
    application creates its tables, and changes them until Atlas has migrations for SQLite.
    The README shows how: in one transaction, change the tables and set `PRAGMA
    user_version`, which says at the next start what the file already has. To rebuild a
    table, that transaction uses the option of rule 44.
38. Atlas starts and ends the transactions of a session. If the application's SQL leaves a
    transaction open, or ends the one of the session, the call returns `errc::invalid_state`,
    and nothing stays open. A script that has both its `BEGIN` and its `COMMIT` is accepted
    outside a session's transaction. If a statement of a script fails, the call returns the
    error of that statement, and Atlas rolls back what the script itself had started.

### Rules: transactions

39. A transaction takes the write lock when it starts, so it fails there, and not at its
    first write, if another connection is writing. With `atlas::access_mode::read_only` it
    does not take the lock, and a write returns `errc::read_only_transaction`. Rule 41 then
    applies, as on PostgreSQL.
40. There is no option for the isolation level: SQLite transactions are always serializable.
41. After SQLite fails or interrupts a statement, the transaction accepts nothing until it is
    rolled back, or rolled back to a savepoint. Other calls return
    `errc::transaction_aborted`. `commit()` does too, and rolls back, as on PostgreSQL. If
    SQLite already ended the whole transaction, going back to a savepoint returns an error.
    An error that Atlas finds by itself, before or after SQLite runs the statement, does not
    stop the transaction.
42. Destroying an active transaction rolls it back. If a commit fails, Atlas rolls the
    transaction back too, and returns the error of the commit. SQLite would leave it open.
43. While a synchronous session has a transaction, its own operations return
    `errc::invalid_state`, as on PostgreSQL. An asynchronous session cannot get into that
    state, by rules 49 and 50.
44. A transaction has the option to turn foreign keys off, for rebuilding a table. With them on,
    dropping the old table can delete rows of other tables (SPEC-0009, rules 21 and 22), and
    SQLite ignores a change of this setting inside a transaction. Atlas turns them off before
    the transaction and runs `PRAGMA foreign_key_check` before the commit. If that returns a
    row, Atlas rolls back and returns `errc::foreign_key_violation`. When the transaction ends,
    in any way, the setting is again what it was.

### Rules: the synchronous session

45. Operations return `atlas::expected<T>` and block the calling thread. One thread at a
    time uses a `database` and its sessions. While one session has a transaction, operations
    of another session on the same `database`, and of the `database` itself, return
    `errc::invalid_state`. Waiting would block the thread that has to finish the transaction.
46. `database::interrupt()` stops the operation that is running, also while it waits for a
    lock. The operation returns `errc::query_canceled`. This is the only function of a
    `database` that another thread may call at any time, for example a window with a cancel
    button. If nothing is running, it does nothing, and the next operation is not affected.

### Rules: the asynchronous session

47. Operations, and opening an `async_database`, return a Boost.Asio awaitable of
    `atlas::expected<T>`. SQLite runs in a thread that belongs to the `async_database`, so the
    thread that awaits is never blocked.
48. The coroutine continues on its own executor, which can be any Boost.Asio executor. An
    `io_context` is not needed. An application with its own event loop, such as one made with
    Qt or GTK, gives an executor that posts to that loop. The README has an example, and Atlas
    has no adapters for toolkits.
49. `run(function)` calls the function in the thread of the database, with a synchronous
    session, and gives back the `atlas::expected<T>` that it returns. Several statements then
    cost one change of thread. The other operations behave as if they were written with it.
    The session, and what the function got from it, must not be used after the function returns.
    A function that returns a session or a transaction does not compile. If the function leaves
    a transaction open, it is rolled back, and the result is `errc::invalid_state`.
50. `transaction(function)` does the same inside a transaction, and also takes the options of
    rules 39 and 44. If the function returns a value, the transaction is committed, and an
    error of the commit is the result (rule 42). If it returns an error, the transaction is
    rolled back. The function has the operations and the savepoints of a transaction, but not
    `commit()` and `rollback()`. There is no transaction handle, so no transaction stays open
    while a coroutine waits for something else.
51. An exception that leaves a function of rule 49 or 50 rolls back what is open, and is
    thrown again where the operation is awaited.
52. Operations run one at a time, in the order they were awaited. A function of rule 49 or 50
    counts as one operation. There is no limit for how long an operation waits for its turn;
    `with_timeout` sets one. The README warns that a function must not wait for another
    operation of the same `async_database`, because that one can never start.
53. Operations own their arguments, and these functions too. That includes the SQL and the
    parameters of `execute()` and `execute_script()`, unlike on PostgreSQL (SPEC-0012, rule 6),
    because another thread reads them. The README says that a function runs in another thread,
    so it must not use the widgets of a window, for example.
54. Cancelling an operation that waits for its turn removes it from the queue. Cancelling one
    that runs interrupts SQLite, also while it waits for a lock. In a function of rule 49 or
    50, every later statement then returns `errc::query_canceled`, also where rule 41 would give
    another code, and nothing more is committed. What a function of rule 49 had already written
    outside a transaction stays. A commit that has started is not stopped.
    The awaitable ends only when the thread has stopped working on it, and throws
    `operation_aborted` as on PostgreSQL. So the connection can be used again at once. If the
    transaction was committed after all, the awaitable returns that result instead.
55. An `async_database` must outlive its operations and sessions, as a pool does, and so must
    the executor that awaits them. Destroying it waits for its thread to end. The README shows
    how to close a window during a query: cancel, await the end, then destroy.
56. `atlas/sqlite_async.hpp` has `with_timeout`, also in a build without PostgreSQL. It works
    with every operation, in the form that takes only the awaitable: by rule 54, nothing is
    left to clean. An exception of a function is thrown again at once, not after the time
    limit. A timeout can be reported for a transaction whose commit had already started, and
    the README says so.

### Rules: errors

57. Errors are `atlas::error`. A new field, `sqlite_code`, has SQLite's
    [extended result code](https://sqlite.org/rescode.html), or 0. `sqlstate` and the other
    fields that only PostgreSQL sends stay empty.
58. These results have a code of their own. Any other is `errc::unknown`, with SQLite's
    message.

| SQLite result | `atlas::errc` |
|---|---|
| `CONSTRAINT_UNIQUE`, `CONSTRAINT_PRIMARYKEY` | `unique_violation` |
| `CONSTRAINT_FOREIGNKEY` | `foreign_key_violation` |
| `CONSTRAINT_NOTNULL` | `not_null_violation` |
| `CONSTRAINT_CHECK` | `check_violation` |
| `BUSY`, `LOCKED` | `database_busy`, new |
| `READONLY`, also for a file opened only to read | `read_only_transaction` |
| `INTERRUPT` | `query_canceled` |
| `CANTOPEN`, `NOTADB` | `connection_failure` |
| An integer `sum` beyond 64 bits | `decoding_failure` |

59. `is_retryable()` is true for `database_busy`. It is false for a SQLite
    `connection_failure`: opening the same file again gives the same error.

## Alternatives

- **Choose the database when the program runs**, with one session over a virtual interface.
  One binary could change databases by configuration. But a type or a feature that a
  database does not have would fail only when it runs, and the API would shrink to what both
  support. Not chosen.
- **A separate library for SQLite.** It would repeat the mappings and the queries, which are
  most of Atlas and the part that both databases can share. Not chosen.
- **Asynchronous file access in the caller's thread**, as
  [sqlite_orm 1.10](https://github.com/fnc12/sqlite_orm/blob/master/docs/async.md) does with
  fibers and io_uring. It needs no second thread, and one thread can serve many databases. But
  it works only on Linux, and a query whose data is already in memory still blocks the thread,
  which a window cannot accept. Not chosen. Rules 48 and 49 follow its `run()` and
  `transaction()`.
- **The transaction handle of PostgreSQL in the asynchronous session.** The code would look the
  same for both databases. But with one connection, every other operation would wait while a
  coroutine that has a transaction waits for something else, and could wait forever. Not chosen.

## Non-goals

- **Migrations for SQLite.** They need their own spec, within
  [SPEC-0009](SPEC-0009-migration-files-for-three-databases.md), and come right after this
  work: an installed application has to update the database of each user. Rule 37 covers the
  time until then.
- **Android.** It is a later step, after this work. Nobody has checked that its NDK compiles
  Atlas, and Android has no SQLite that native code may use.
- **Databases that other programs created.** Their tables often keep a boolean or a date as
  text, which rule 17 refuses. An application can read them with its own types and a
  `sqlite_codec`.
- **MySQL.** It is no longer planned. In SPEC-0009, the rules for MySQL bind no one, and
  `mysql` stays reserved as a dialect. The files that already exist do not change.
- **A synchronous session for PostgreSQL.** It would help scripts and tools, and rule 4 makes
  it cheaper. `atlas::pg::connection` already runs SQL synchronously.
- **More than one connection in an `async_database`.** Reads could then run in parallel.
  Writes could not, because SQLite has one writer at a time.
- **Copying data between a local database and a PostgreSQL server.**
- **PostgreSQL on Windows, and the Microsoft compiler.** SPEC-0008 leaves both out.
- **`with_retry` for SQLite.** The wait for a lock already covers the usual reason to retry.
- **Encrypted databases.** Rule 9 lets a project link a SQLite that has encryption, but Atlas
  has no option for the key.
- **Interfaces for other languages**, such as C, Go, Swift, Kotlin or Java.

## Left to the implementation

- The names and the shape of the types that separate a backend from the shared code.
- The types of the parameters and the rows of `execute()`. The README shows how to read
  `PRAGMA user_version` with them.
- How to get the results of rules 23 to 28, for example with SQL, with an option of the
  connection, with a function registered in it or with a different list of parameters.

## Delivery

Each step is merged on its own and leaves PostgreSQL working. After step 3, Atlas with SQLite
is complete for an application that uses it from one thread, or from a thread of its own.

1. Confirm that Clang on Windows compiles the headers that both databases share. If it does
   not, the owner decides whether Windows waits. The other platforms go on.
2. Separate what is specific to PostgreSQL, and create `atlas::core`. The behaviour does not
   change.
3. The SQLite driver, its values, tables and queries, and the synchronous session.
4. The asynchronous session.

## Acceptance

- The PostgreSQL tests pass with unchanged expectations, and a program written against the
  README compiles unchanged.
- A project builds, installs and uses `atlas::sqlite` on a machine without libpq. A program
  that links only `atlas::atlas` does not depend on SQLite, and the reverse.
- The same project does not need Boost if it uses only the synchronous session.
- The headers of `atlas::core` and `atlas::sqlite` include nothing from Boost, libpq or POSIX.
- CI does what the table of rule 11 says for each platform. On Ubuntu it does so with Boost
  1.83. SPEC-0012 leaves the thread sanitizer out of CI, so that check is done by hand.
- A database opens at a path with accents and Japanese characters, on Windows too.
- One set of entities and queries runs against both databases in the tests, and gives equal
  results, apart from rule 29. It covers every type in rule 13 that PostgreSQL also has, their
  smallest and largest values, NULL, joins, grouping, totals, `having()`, `like()`, `in()` with
  an empty list, NULL order, and `offset()` without `limit()`.
- The other types of rule 13, such as unsigned integers, are tested on SQLite alone.
- Each value in rule 16 is refused, and a `STRICT` table refuses text in an integer column.
- Each mapping in rule 21 is refused.
- After the last row is deleted, a new row gets a key that was never used.
- Each code in rule 58 is returned for the situation it describes.
- A write lock held by another connection gives `database_busy` when a transaction starts,
  after the configured wait.
- An application creates all its tables and sets `user_version` in one transaction. A failure
  in the middle leaves no table and the old version.
- After a statement fails in a transaction, `commit()` returns `transaction_aborted`, nothing
  was saved, and another connection can write.
- A destroyed transaction of the synchronous session leaves nothing behind.
- In the asynchronous session, a function that returns an error, and one that throws, leave
  nothing behind. The next operation works. A function that leaves a transaction open gets
  `invalid_state`, and one that returns a transaction does not compile.
- `with_timeout` around a function that throws gives that exception well before the limit.
- Destroying an `async_database` after its operations were cancelled and awaited ends its
  thread.
- Operations that several coroutines await at the same time, transactions included, all finish,
  and each transaction is applied as a whole.
- A database opened only to read, in a directory that cannot be written, can be read.
- Rebuilding a table with the option of rule 44 keeps the rows that reference it with `ON
  DELETE CASCADE`. A rebuild that leaves a row referencing nothing is rolled back. Foreign keys
  are enforced again after a commit, an error, an exception and a cancellation.
- A commit that fails on a deferred foreign key leaves no transaction open, and the next
  operation is saved.
- SQL that opens or ends a transaction returns `invalid_state` as rule 38 says, and a script
  that fails after its own `BEGIN` returns the error of the statement. Neither leaves a
  transaction open.
- A read-only transaction starts while another connection is writing, and refuses a write.
- While one synchronous session has a transaction, another one on the same `database` gets
  `invalid_state`.
- `execute()` of an `async_database` works when its SQL and parameters were temporaries that
  are destroyed before the awaitable starts.
- With each journal setting, the file has the journal that rule 30 says.
- While one `database` has a write transaction, another one on the same file reads without
  waiting. Two processes that write at the same time both succeed, or one gets `database_busy`
  after its wait.
- `interrupt()` from another thread ends a slow query and a wait for a lock, and the next
  operation works. With nothing running, it does not affect the next operation.
- While a slow query runs in an `async_session`, a timer on the same `io_context` still fires
  on time. The same works on an executor over a plain queue, without an `io_context`.
- A cancelled query stops, and the next operation on the same `async_database` works. A
  transaction that waits for a lock and is cancelled ends long before its wait would. A
  function of `transaction()` that is cancelled between two statements commits nothing.
- An unsupported column type, each column in rule 19 that does not compile, and a type or an
  enum with only a `postgres_codec` fail to compile with SQLite, with the message of rule 3.
- The thread sanitizer reports nothing in the tests of the asynchronous session.

## Evidence

Tested on 2026-12-28 and 2026-12-29 with `main` at `016df68`, Apple Clang 21, SDK iOS 27.3 and SQLite 3.54.0.
The prototype was thrown away.

- An entity with eight columns was inserted, read, updated and removed with the SQL that
  Atlas generates today, unchanged.
- The same program, with the query and codec headers, compiled and linked for iOS 16.3, 17
  and 26 without libpq. It failed for iOS 16.0, which has no `std::to_chars` for
  floating-point numbers. It was not run on a device or a simulator.
- With parameters sent as text, `HAVING COUNT(*) >= $2` with the value 1 returned no row for
  a group of one. With an integer parameter it returned the row.
- `LIKE 'x'` also matched `X`, and a backslash did not escape. `ORDER BY` put NULL first. A
  column that was not grouped was accepted, with the value of some row. `NaN` became NULL.
  Foreign keys were not enforced until turned on.
- `= ANY(...)`, `GENERATED ... AS IDENTITY` and `OFFSET` without `LIMIT` were errors.
- With a transaction that reads and then writes, SQLite returned `BUSY_SNAPSHOT` at the write
  when another connection had written in between. With `BEGIN IMMEDIATE` it did not.
- Without `AUTOINCREMENT`, the key of the last deleted row was used again. An integer primary
  key with a default of 42 got 1.
- `DELETE FROM t WHERE "email" IS NOT NULL`, on a table without that column, removed every row.
  With SQLite's option for text between double quotes turned off, it was an error.
- `sum` over the `float` values 16777216, 1 and 1 was 16777218, and 16777216 on PostgreSQL 18.
- `sqlite3_interrupt` did not end the wait for a lock: with a limit of 3 seconds, `BEGIN
  IMMEDIATE` still took 3.05.
- A coroutine on an executor over a plain queue, without an `io_context`, awaited a query that
  ran in another thread and continued in the thread of the queue.
- With a WAL database open, a copy of the main file alone had no tables. A second connection
  read while the first one had a write transaction.
- A commit that failed on a deferred foreign key, and one that got `BUSY`, left the transaction
  open.
- Today's `with_timeout`, with an operation that throws at once and a limit of 2 seconds,
  returned a timeout after 2 seconds.
- `sqlite3_interrupt` with nothing running did not affect the next statement.
- With foreign keys on, rebuilding a table in a transaction deleted the row that referenced it
  with `ON DELETE CASCADE`, without an error. With them off before the transaction, the row
  stayed.

Not tested: Windows, the asynchronous session, and which SQLite version iOS 16.3 has.
