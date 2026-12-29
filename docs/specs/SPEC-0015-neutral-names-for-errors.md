# SPEC-0015 — Neutral Names for Errors

**Status:** Delivered
**Date:** 2026-12-25
**Areas:** async-runtime, data-mapper
**Components:** include/atlas/pg, include/atlas/async, include/atlas/atlas.hpp, README.md
**Related:** SPEC-0004, SPEC-0009, SPEC-0016
**Supersedes:** None
**Tracking:** jdiego/atlas#89
**Approved-by:** Diego Saraiva

---

## Context

An application names Atlas's error type in its own functions. The README writes `atlas::pg_expected<T>` in every signature, `atlas::pg::error` in every codec, and `atlas::pg::errc` when it checks what went wrong. All three names say PostgreSQL.

MySQL and SQLite are planned ([SPEC-0009](SPEC-0009-migration-files-for-three-databases.md)), and each application will use one database. Every application written until then would carry PostgreSQL's name in code that has nothing to do with it. The decision to add neutral names now was made in [jdiego/atlas#71](https://github.com/jdiego/atlas/issues/71).

## Decision

Atlas offers one neutral name for each of the three, and its documentation uses them. They are other names for the same types, so no behaviour changes.

### Rules

1. `atlas::error` is `atlas::pg::error`, `atlas::errc` is `atlas::pg::errc`, and `atlas::expected<T>` is `std::expected<T, atlas::error>`.
2. The header `atlas/error.hpp` declares the three names, and `atlas/atlas.hpp` includes it.
3. `atlas::pg::error`, `atlas::pg::errc`, `atlas::pg_expected<T>` and `atlas::pg_awaitable<T>` stay, and are not deprecated.
4. The README uses the neutral names in its text and its examples. It says once that they are the types of `atlas::pg`, and that fields such as `sqlstate` hold what PostgreSQL sent.
5. Atlas's own headers and sources keep the names that they use today.

## Non-goals

- **An error type that does not depend on the database.** The fields and the codes stay those of PostgreSQL. What another database puts in them is decided when it is built.
- **An abstract database interface.** SPEC-0009 leaves it until a second database is being built.
- **A neutral name for `pg_awaitable<T>`, `pg_uuid` or `postgres_codec<T>`.**

## Compatibility

The new names can hide or clash with others that a program writes without a namespace. Three kinds of code no longer compile:

- code that has `using namespace atlas;` and also takes `error`, `errc` or `expected` from another `using namespace`, such as `std`, `boost::asio` or `boost::system`;
- code that has `using namespace atlas;` and declares one of the three names itself in the global namespace;
- a specialization such as `struct atlas::postgres_codec<Email>` that writes `expected<T, E>` or `errc` and means those of `std`. Names inside it are looked up in `atlas` first, even without `using namespace atlas;`. The README's example writes `std::expected` and is not affected.

The fix is to write the namespace. The pull request and the README's section on errors say so.

## Acceptance

- A program that includes only `atlas/error.hpp` compiles, and one that includes `atlas/atlas.hpp` can use the three names.
- A function that returns `atlas::expected<T>` can return the result of a session operation, and one that takes `atlas::expected<T>` deduces `T` from it.
- A `postgres_codec` written with `atlas::error` and `atlas::expected` encodes and decodes.
- Code that writes the names of rule 3 with their namespace compiles as before, without a warning.
- The README has no `pg_expected`, `pg::error` or `pg::errc` outside the sentence of rule 4.
- The existing test suite passes without changes.
