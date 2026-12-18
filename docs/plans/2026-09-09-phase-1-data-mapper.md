# Phase 1 Data Mapper Implementation Plan

**Goal:** Build the first asynchronous, expected-based Atlas Data Mapper vertical slice for plain C++ entities mapped by ADL.

**Architecture:** Reuse `table_t`, the async pool, and PostgreSQL text parameters. Add ADL mapping and codecs as compile-time/public frontends, then place SQL generation and decoding behind a non-template `database` plus templated `session` methods. Keep schema types out of runtime resource types.

**Tech Stack:** C++23, Boost.Asio coroutines, `std::expected`, libpq text protocol, boost-ext/ut, CMake 3.25+.

## Global Constraints

- Target C++23; do not require C++26 reflection.
- Entities remain plain C++ types with external, macro-free mappings.
- Runtime operations are asynchronous and return `std::expected` inside `asio::awaitable`.
- Every user value is passed as a PostgreSQL parameter.
- Do not add Active Record, implicit dirty tracking, code generation, or schema synchronization.
- Do not commit design or plan documents.

---

### Task 1: ADL mapping and generated metadata

**Files:**
- Create: `include/atlas/schema/mapping.hpp`
- Modify: `include/atlas/schema/constraints.hpp`
- Modify: `include/atlas/schema/column.hpp`
- Modify: `include/atlas/schema/table.hpp`
- Test: `test/src/schema/test_mapping.cpp`

**Interfaces:**
- Produces: `mapping_of<T>()`, `mapped_entity<T>`, `make_schema<T...>()`, `generated_t`, and `generated()`.
- Consumes: existing `make_table`, `make_column`, and `make_storage`.

- [ ] Write compile-time tests demonstrating ADL discovery and generated metadata.
- [ ] Build the focused target and verify failure because the APIs do not exist.
- [ ] Implement unqualified ADL lookup, schema construction, entity-column validation, and the generated constraint.
- [ ] Build and run the suite; verify all tests pass.

### Task 2: Expected-based PostgreSQL codecs and row materialization

**Files:**
- Create: `include/atlas/postgres/codec.hpp`
- Modify: `include/atlas/schema/type_traits.hpp`
- Modify: `include/atlas/schema/serde.hpp`
- Modify: `include/atlas/pg/error.hpp`
- Test: `test/src/postgres/test_codec.cpp`
- Test: `test/src/schema/test_serde.cpp`

**Interfaces:**
- Produces: `postgres_codec<T>::encode`, `postgres_codec<T>::decode`, `encode_parameter`, and `decode_row`.
- Consumes: `pg::result::get`, mapping descriptors, and `pg::error`.

- [ ] Write tests for primitives, optional NULL, malformed values, and real `pg::result`-compatible decoding.
- [ ] Build and verify the missing-codec/decode APIs fail.
- [ ] Implement owning text encodings and non-throwing expected-based decoders.
- [ ] Adapt legacy serde helpers through the codec layer without breaking existing callers.
- [ ] Run all tests and verify green.

### Task 3: CRUD statement generation

**Files:**
- Create: `include/atlas/runtime/crud.hpp`
- Test: `test/src/runtime/test_crud.cpp`

**Interfaces:**
- Produces internal `insert_command`, `find_command`, `update_command`, and `remove_command`, each containing SQL plus owning nullable parameters.
- Consumes `mapping_of<Entity>()`, primary-key/generated metadata, and codecs.

- [ ] Write exact SQL and parameter-order tests for generated insert, PK lookup, full update, and delete.
- [ ] Build and verify failure because command generation is missing.
- [ ] Implement single-primary-key selection and parameterized commands.
- [ ] Add static assertions for zero or multiple primary keys when CRUD is instantiated.
- [ ] Run the complete suite and verify green.

### Task 4: Database and session execution

**Files:**
- Create: `include/atlas/runtime/database.hpp`
- Create: `include/atlas/runtime/session.hpp`
- Create: `include/atlas/atlas.hpp`
- Modify: `include/atlas/async/transaction.hpp`
- Test: `test/src/runtime/test_session.cpp`

**Interfaces:**
- Produces: non-template `database`, `session`, async CRUD methods, and `session::transaction()`.
- Consumes: the CRUD commands, `pool::execute`, `pool::begin`, and row decoding.

- [ ] Write compile-time/API tests using a fake executor seam and plain ADL-mapped entity.
- [ ] Build and verify failure due to missing runtime types.
- [ ] Implement parameter-view lifetime management and session CRUD semantics.
- [ ] Add not-found, multiple-row, decoding, and affected-row behavior.
- [ ] Run all tests and verify green.

### Task 5: PostgreSQL vertical-slice tests and CI

**Files:**
- Create: `test/runtime/test_session_integration.cpp`
- Modify: `test/CMakeLists.txt`
- Modify: `.github/workflows/ubuntu.yml`
- Modify but do not commit: `README.md`

**Interfaces:**
- Exercises public `atlas/atlas.hpp` only.

- [ ] Add conditional live-PostgreSQL tests for generated insert, nullable field, find/get, update, delete, rollback, and injection payload preservation.
- [ ] Run the test locally and verify it skips cleanly without a configured PostgreSQL URL.
- [ ] Provision PostgreSQL in Ubuntu CI and expose `ATLAS_TEST_DB_URL`/`ATLAS_TEST_CONNINFO`.
- [ ] Replace the template README content with the Phase 1 philosophy and minimal asynchronous example, leaving it uncommitted.
- [ ] Run debug build, full CTest, and warnings-as-errors; verify zero failures.
