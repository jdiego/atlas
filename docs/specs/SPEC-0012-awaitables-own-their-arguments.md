# SPEC-0012 — Awaitables Own Their Arguments

**Status:** Delivered
**Date:** 2026-12-25
**Areas:** async-runtime, data-mapper, ci
**Components:** include/atlas/runtime, include/atlas/async, src/async, .github/workflows
**Related:** SPEC-0001, SPEC-0003, SPEC-0004, SPEC-0005, SPEC-0014, SPEC-0016
**Supersedes:** None
**Tracking:** jdiego/atlas#74
**Approved-by:** Diego Saraiva

---

## Context

An `asio::awaitable` starts when it is awaited, not when the function is called. `insert`, `find`, `get`, `update` and `remove` of `session` and `session_transaction` are coroutines that keep only a reference to their argument. If the argument is gone by the time the awaitable starts, they read freed memory:

```cpp
co_spawn(io, session.insert(User{.name = "Ada"}), done); // reads a destroyed User
co_await session.insert(User{.name = "Ada"});            // safe
```

AddressSanitizer confirms it for `insert`, `find` and `with_retry`. Savepoints and `async_connection::connect` have the same shape, although nobody reproduced those. `select`, `update<T>()` and `remove<T>()` are already safe: their headers promise that the awaitable "may outlive this object, but not its owner". No test covers the unsafe form, and CI has no sanitizer job that would find it.

## Decision

Every awaitable that Atlas returns owns what it was given, apart from the low-level functions of rule 6. It refers only to the object that runs it.

### Rules

1. `insert`, `find`, `get`, `update` and `remove` of `session` and `session_transaction` read their argument before they return. Destroying or changing the argument after the call has no effect on the statement.
2. Nothing is sent until the awaitable is awaited. An argument that cannot be encoded, and a session with an active transaction, are still reported as the result of the awaitable, not at the call. If both apply, the result is the `invalid_state` of the session, as today.
3. `with_retry` owns its operation and calls the same instance in every attempt. It moves from an rvalue and copies an lvalue. An application that wants its own object to be used passes `std::ref(operation)`. This changes two calls: an lvalue that cannot be copied no longer compiles, and an lvalue that keeps state no longer sees it change. The pull request and the comment of `with_retry` say so.
4. `savepoint`, `rollback_to` and `release_savepoint` of `transaction` and `session_transaction`, and `async_connection::connect`, own their text. Their parameters stay `std::string_view`, so every call that compiles today still compiles. On a transaction that has ended, the result is `invalid_state` even if the name is not valid, as today.
5. The object that runs the operation must stay alive, and must not be moved, until the awaitable finishes: the session and its `database`, the transaction handle, the pool or the connection.
6. `execute(sql, params)` and `execute_prepared(sql, params)`, on every class that has them, keep references. The SQL and the parameters must live until the awaitable finishes.
7. The README states rules 1, 5 and 6 where it introduces sessions and raw statements, and so do the comments of the functions they name. `CLAUDE.md` lists rules 1 to 6 with the invariants that are easy to break.
8. Each pull request runs the unit test suite in CI with the `asan` preset (AddressSanitizer and UndefinedBehaviorSanitizer) on Ubuntu with PostgreSQL 18. A report from either sanitizer fails the job, and so does a test that is skipped because it has no server.

## Non-goals

- **Copying the SQL and the parameters of `execute()`.** It is the low-level interface, and every statement would pay for the copies.
- **Sharing one implementation between `session` and `session_transaction`.** [SPEC-0014](SPEC-0014-remove-unused-and-repeated-code.md) covers it, after this one.
- **A ThreadSanitizer job in CI.**
- **`with_timeout`.** It already takes its operation by value.

## Acceptance

- For `session` and `session_transaction`, each operation of rule 1 gives the right result when its argument was a temporary that is destroyed before the awaitable starts, and AddressSanitizer reports nothing.
- An entity that changes between the call and the `co_await` is stored with the values it had at the call.
- `with_retry` runs a temporary lambda that owns a string, through `co_spawn`, without a report, and its second attempt sees what the first one changed in the lambda. An operation that can only be moved works as an rvalue and through `std::ref`.
- Each function of rule 4 works with a temporary `std::string` that is destroyed before the awaitable starts, and still compiles with a `std::string_view`.
- A key out of the column's range still gives `invalid_argument` as the result of the awaitable, and a session with an active transaction still gives `invalid_state`.
- The tests of rules 1, 3 and 4 create the awaitable in a plain function, not in a coroutine, and use text too long to be stored inside a `std::string`. In other forms AddressSanitizer can miss the defect.
- The CI job of rule 8 passes. The pull request that adds each fix shows its tests failing without it.
- The existing test suite passes without changed expectations.
