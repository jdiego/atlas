# Session Select Implementation Plan (Phase 2, PR 1)

**Goal:** Run typed single-entity queries from a session with `all()`, `first()` and `one()`, with every value going through `postgres_codec`.

**Architecture:** Each query renders once into a `sql_command` (SQL plus nullable parameters), or an error. `entity_select` wraps the existing `select_query_impl`, renders when a terminal is called, and hands the command to its session or session transaction.

**Tech Stack:** C++23, Boost.Asio coroutines, libpq 18, boost.ut 2.3.1, CMake/CTest.

**Spec:** `docs/specs/2026-12-15-phase-2-typed-queries-design.md`, delivery step 1. Operators, comparison checks, targeted `update`/`remove`, transaction options and the statement cache belong to later plans.

## Global Constraints

- `postgres_codec<T>` is the only way a value reaches SQL.
- Nothing in the query layer throws; fallible calls return `std::expected<T, pg::error>`.
- Every user value is a PostgreSQL parameter; every table and column name is quoted.
- New public functions are `[[nodiscard]]`. No libpq types in public headers.
- The code must build with GCC 14, and with Clang 23 targeting macOS 15.
- Do not run `make fix-format`; format only files this plan creates.

Commands used below, from the repository root:

```bash
export PKG_CONFIG_PATH=/opt/homebrew/opt/postgresql@18/lib/postgresql/pkgconfig
export ATLAS_TEST_CONNINFO="host=localhost port=5432 user=<user> dbname=test_atlas_p2"
/opt/homebrew/opt/postgresql@18/bin/createdb -h localhost test_atlas_p2   # once; dropdb at the end
cmake --preset dev                                                        # once
BUILD="cmake --build --preset dev -j 5"
SUITE=./build/dev/bin/atlas_test_suite
```

## Review Focus

1. `.where(a).where(b)` drops `a` today, so a query returns too many rows. Expected: both apply. (Task 2)
2. A table whose name does not start with an ASCII letter, such as `"2026_orders"`, gets an invalid alias. Expected: it can be queried. (Task 2)
3. One undecodable row in the middle of `all()`. Expected: the decoding error, not a partial vector. (Task 4)
4. A terminal's awaitable stored and awaited after the builder is gone. Expected: it works, also under ASan. (Task 4)
5. A predicate value that cannot be encoded, such as text with an embedded NUL. Expected: `invalid_argument`, and the session stays usable. (Tasks 2 and 4)

---

### Task 1: Shared command type and non-throwing column lookup

**Files:**
- Create: `include/atlas/postgres/sql_command.hpp`
- Modify: `include/atlas/schema/table.hpp`, `include/atlas/runtime/crud.hpp`, `include/atlas/runtime/session.hpp`
- Test: `test/src/schema/test_table.cpp`, `test/src/runtime/test_crud.cpp`

**Interfaces:**
- Produces, in `namespace atlas`:
  - `using sql_parameter = std::optional<std::string>;`
  - `using sql_parameters = std::vector<sql_parameter>;`
  - `struct sql_command { std::string sql; sql_parameters parameters; };`
  - `table_t::try_find_column(MemberPtr ptr) const -> std::optional<detail::column_ref<Columns...>>`, `constexpr`
- Removes `detail::owned_parameter`, `detail::owned_parameters` and `detail::crud_command`; CRUD uses the types above.

- [ ] **Step 1: Write the failing test** in `test_table.cpp`, adding an unmapped `int32_t extra{}` member to its `User`:

```cpp
"try_find_column reports an unmapped member without throwing"_test = [] {
    constexpr auto t = atlas::make_table<User>("users", atlas::make_column("id", &User::id));
    static_assert(t.try_find_column(&User::id)->name == "id");
    static_assert(!t.try_find_column(&User::extra).has_value());
};
```

- [ ] **Step 2: Run `$BUILD`.** Expected: FAIL, no member named `try_find_column`.
- [ ] **Step 3: Implement `try_find_column`** by moving the search out of `find_column`, which keeps throwing for DDL and delegates to it.
- [ ] **Step 4: Add `sql_command.hpp`** and replace the three `detail` types in `crud.hpp`, `session.hpp` and `test_crud.cpp`. No behavior changes.
- [ ] **Step 5: Run `$BUILD && $SUITE`.** Expected: exit 0.
- [ ] **Step 6: Commit** `refactor: share the SQL command type and add a non-throwing column lookup`

### Task 2: Render queries once, through the codecs

**Files:**
- Modify: `include/atlas/query/sql_serialize.hpp`, `predicate.hpp`, `select.hpp`, `update.hpp`, `remove.hpp`, `insert.hpp`
- Delete: `src/query/sql_serialize.cpp`
- Create: `test/src/query/test_query_values.cpp`
- Test: the existing files in `test/src/query/`

**Interfaces:**
- Consumes: Task 1's types and `try_find_column`.
- Produces:

```cpp
enum class column_style { qualified, bare };   // u."id" for SELECT, "id" for UPDATE and DELETE

struct serialize_context {
    column_style columns = column_style::qualified;
    sql_parameters params;
    std::optional<pg::error> error;            // the first failure only

    template<postgres_parameter T>
    [[nodiscard]] auto bind(const T &value) -> std::string;   // "$N"
    void fail(pg::error failure);
};

// On select_query_impl, update_query_impl, remove_query and insert_query_impl:
[[nodiscard]] auto to_command(const storage_t<Tables...> &) const -> std::expected<sql_command, pg::error>;
[[nodiscard]] auto to_sql(const storage_t<Tables...> &) const -> std::string;
[[nodiscard]] auto params(const storage_t<Tables...> &) const -> std::expected<sql_parameters, pg::error>;
```

- `serialize_column_ref` and `serialize_aggregate` take a `serialize_context &` as a third argument.
- `detail::table_alias<Tag>(std::string_view table_name) -> std::string` is the only place an alias is chosen.

Decisions:
- When encoding fails, `bind` records the error, pushes a null parameter and still returns its placeholder, so numbering stays correct.
- An unmapped member records `errc::mapping_failure` with the table name in the message. `to_sql()` cannot report it, so it emits `/* ERROR: unmapped column */`, following the header's existing rule for ill-formed queries.
- `walk_predicate` loses its `EmitSql` parameter. The DELETE copies (`walk_delete_rhs`, `walk_delete_predicate`, `serialize_delete_*`) and `collect_predicate_params` go away; `column_style::bare` replaces them.
- A second `.where()` on SELECT, UPDATE or DELETE combines with the first through `and_`.
- `table_alias` lowercases an initial ASCII letter and otherwise returns `t`.
- `predicate.hpp` requires `postgres_parameter` where it required `detail::serializable`.

- [ ] **Step 1: Write the failing tests** in `test_query_values.cpp`. Map an `Order` with `std::int64_t id` (primary key, generated), `double total`, `std::optional<std::string> note`, `Status status` (an `enum class` over `std::int16_t`, `paid = 2`) and an unmapped `std::int32_t cached`, in table `"2026_orders"`; `schema` is its `make_schema`.

```cpp
"doubles keep their precision"_test = [] {
    const auto command = select_all<Order>().where(eq(&Order::total, 0.1234567)).to_command(schema);
    expect(command.has_value() >> fatal);
    expect(command->parameters == sql_parameters{{"0.1234567"}});
};
"enums bind through their codec"_test = [] {
    const auto parameters = select_all<Order>().where(eq(&Order::status, Status::paid)).params(schema);
    expect(parameters.has_value() >> fatal);
    expect(*parameters == sql_parameters{{"2"}});
};
"an unmapped member is a mapping failure"_test = [] {
    const auto command = select_all<Order>().where(eq(&Order::cached, 1)).to_command(schema);
    expect(!command.has_value() >> fatal);
    expect(command.error().code == pg::errc::mapping_failure);
};
"text that cannot be encoded is reported"_test = [] {
    const auto command = remove<Order>().where(eq(&Order::note, std::string{"a\0b", 3})).to_command(schema);
    expect(!command.has_value() >> fatal);
    expect(command.error().code == pg::errc::invalid_argument);
};
"update can set a nullable column to NULL"_test = [] {
    const auto command = update<Order>().set(&Order::note, std::optional<std::string>{})
                             .where(eq(&Order::id, std::int64_t{1})).to_command(schema);
    expect(command.has_value() >> fatal);
    expect(command->sql == R"(UPDATE "2026_orders" SET "note" = $1 WHERE "id" = $2)");
    expect(command->parameters == sql_parameters{std::nullopt, {"1"}});
};
"repeated where calls combine"_test = [] {
    const auto sql = select(&Order::id).from<Order>()
                         .where(gt(&Order::total, 1.0)).where(eq(&Order::status, Status::paid)).to_sql(schema);
    expect(sql == R"(SELECT t."id" FROM "2026_orders" t WHERE (t."total" > $1 AND t."status" = $2))");
};
```

Repeat the last test for `update` and `remove`.

- [ ] **Step 2: Run `$BUILD`.** Expected: FAIL, no member named `to_command`.
- [ ] **Step 3: Implement the interfaces** above. Rewrite the `next_param` tests against `bind`, and update `params()` expectations to compare with `sql_parameters`. Existing SQL expectations must not change.
- [ ] **Step 4: Run `$BUILD && $SUITE`.** Expected: exit 0.
- [ ] **Step 5: Commit** `fix: render query values through the PostgreSQL codecs`

### Task 3: Skip generated columns on insert and remove the legacy serde

**Files:**
- Modify: `include/atlas/query/insert.hpp`
- Delete: `include/atlas/schema/serde.hpp`, `test/src/schema/test_serde.cpp`
- Create: `test/src/postgres/test_decode_row.cpp`
- Test: `test/src/query/test_query_values.cpp`

**Interfaces:**
- Consumes: `to_command` from Task 2.
- Removes `value_serializer`, `value_deserializer`, `to_params` and `from_result`.

- [ ] **Step 1: Write the failing test:**

```cpp
"a whole-object insert leaves generated columns to the database"_test = [] {
    const auto command = insert<Order>().value(Order{.total = 1.5, .status = Status::paid}).to_command(schema);
    expect(command.has_value() >> fatal);
    expect(command->sql == R"(INSERT INTO "2026_orders" ("total", "note", "status") VALUES ($1, $2, $3))");
    expect(command->parameters == sql_parameters{{"1.5"}, std::nullopt, {"2"}});
};
"an insert without writable columns uses the defaults"_test = [] {
    // Counter maps only a generated id, in table "counters".
    expect(insert<Counter>().value(Counter{}).to_sql(atlas::make_schema<Counter>()) ==
           R"(INSERT INTO "counters" DEFAULT VALUES)");
};
```

- [ ] **Step 2: Run `$BUILD && $SUITE`.** Expected: both new tests FAIL; the first lists `"id"`.
- [ ] **Step 3: Implement** the skip and the `DEFAULT VALUES` form in `insert_query_impl`.
- [ ] **Step 4: Move the two `decode_row` tests** and their `expected_result` helper from `test_serde.cpp` to `test_decode_row.cpp`, then delete the serde header and its tests. `grep -rnE "serde\.hpp|value_(de)?serializer|from_result|to_params" include src test` must print nothing.
- [ ] **Step 5: Run `$BUILD && $SUITE`.** Expected: exit 0.
- [ ] **Step 6: Commit** `fix: leave generated columns out of whole-object inserts`

### Task 4: Session queries

**Files:**
- Create: `include/atlas/runtime/select.hpp`, `test/src/runtime/test_select.cpp`, `test/cmake/check_invalid_queries.cmake`, `test/cmake/invalid-query/query.cpp`
- Modify: `include/atlas/runtime/session.hpp`, `include/atlas/atlas.hpp`, `test/CMakeLists.txt`

**Interfaces:**
- Consumes: `select_all<Entity>()`, `to_command`, `decode_row`, `mapping_of`, `make_schema`.
- Produces `session::select<Entity>()` and `session_transaction::select<Entity>()`, returning:

```cpp
template<mapped_entity Entity, typename Owner, typename Query>
class entity_select {
public:
    template<is_predicate Predicate> [[nodiscard]] auto where(Predicate &&) &&;
    template<typename T> [[nodiscard]] auto order_by(T Entity::*, bool ascending = true) &&;
    [[nodiscard]] auto limit(std::size_t) && -> entity_select;
    [[nodiscard]] auto offset(std::size_t) && -> entity_select;

    [[nodiscard]] auto all() && -> pg_awaitable<std::vector<Entity>>;
    [[nodiscard]] auto first() && -> pg_awaitable<std::optional<Entity>>;
    [[nodiscard]] auto one() && -> pg_awaitable<Entity>;
};
```

- `session` and `session_transaction` each gain a private `auto run(sql_command command) -> pg_awaitable<pg::result>` and befriend `entity_select`. The session's version returns the existing `invalid_state` error while a transaction is active.

Decisions:
- Terminals are ordinary functions. Each renders into `std::expected<sql_command, pg::error>` and passes it **by value** to a coroutine in `atlas::detail`, with a pointer to the owner. No coroutine captures the builder.
- `first()` uses `min(limit, 1)` and `one()` uses `min(limit, 2)`.
- `one()` returns `not_found` for no rows and `multiple_rows` for two.

- [ ] **Step 1: Add the compile-rejection check.** `query.cpp` filters `select_all<User>()` by `&Post::id` and renders it with `make_schema<User>()`. The script follows `check_invalid_mappings.cmake`, with a `valid` control, and expects `Entity is not registered in this storage`. Register it as `atlas_rejects_invalid_queries`. The rule already holds, so it passes at once; PR 2 extends it.
- [ ] **Step 2: Write the failing live tests** in `test_select.cpp`, following `test_session.cpp`: skip without `ATLAS_TEST_CONNINFO`, create the table from the mapping's DDL, and use table `atlas_phase2_people`. Seed `Ana/30/ana@x`, `Bia/25/NULL`, `Caio/30/NULL` (name, age, email).

```cpp
// all
auto adults = co_await db.select<Person>().where(atlas::eq(&Person::age, 30)).order_by(&Person::name).all();
expect(names(*adults) == std::vector<std::string>{"Ana", "Caio"});
auto nobody = co_await db.select<Person>().where(atlas::gt(&Person::age, 99)).all();
expect(nobody->empty());
auto page = co_await db.select<Person>().order_by(&Person::name, false).limit(1).offset(1).all();
expect(names(*page) == std::vector<std::string>{"Bia"});
// first
auto youngest = co_await db.select<Person>().order_by(&Person::age).first();
expect((*youngest)->name == "Bia");
auto none = co_await db.select<Person>().limit(0).first();
expect(!none->has_value());
// one
auto bia = co_await db.select<Person>().where(atlas::eq(&Person::name, std::string{"Bia"})).one();
expect(bia->age == 25);
expect(!bia->email.has_value());
auto missing = co_await db.select<Person>().where(atlas::eq(&Person::age, 99)).one();
expect(missing.error().code == pg::errc::not_found);
auto several = co_await db.select<Person>().where(atlas::eq(&Person::age, 30)).one();
expect(several.error().code == pg::errc::multiple_rows);
```

Give each of these its own test, which also asserts `has_value()` before dereferencing:

| Test | Setup | Assertion |
| --- | --- | --- |
| `a predicate payload stays a value` | filter by name `x' OR '1'='1` | empty vector |
| `a stored awaitable outlives its builder` | `auto pending = db.select<Person>().all();`, then `co_await std::move(pending)` | three rows |
| `an unencodable value leaves the session usable` | filter by `std::string{"a\0b", 3}`, then query normally | `invalid_argument`, then three rows |
| `one undecodable row fails the whole read` | a second entity on the same table maps the `name` text column to `std::int32_t`; names are `1`, `oops`, `3` | `decoding_failure` |
| `queries see their own transaction` | insert through the transaction, then select through it | the new row is returned |
| `the session refuses queries during a transaction` | `db.select<Person>().all()` while a transaction is open | `invalid_state` |

- [ ] **Step 3: Run `$BUILD`.** Expected: FAIL, no member named `select` in `atlas::session`.
- [ ] **Step 4: Implement** `select.hpp` and the session hooks, and include it from `atlas.hpp`.
- [ ] **Step 5: Run `$BUILD && ctest --preset dev`.** Expected: 7 of 7 tests pass.
- [ ] **Step 6: Commit** `feat: query entities from a session`

### Task 5: Documentation and full verification

**Files:**
- Modify: `README.md`, the project guide

- [ ] **Step 1: Add a "Queries" section to `README.md`** after "CRUD": one `select` example using the named predicates, the `all`/`first`/`one` table from the spec, and a note that repeated `where()` calls combine. Update "Current boundaries": single-entity selects run; joins and projections only generate SQL.
- [ ] **Step 2: Update the project guide:** replace the `serde.hpp` entry with `postgres/codec.hpp`, and describe `to_command` and `runtime/select.hpp` in one line each.
- [ ] **Step 3: Run the suite under ASan and UBSan:** `cmake --preset asan && cmake --build --preset asan -j 5 && ./build/asan/bin/atlas_test_suite`. Expected: exit 0 and no `runtime error`.
- [ ] **Step 4: Reproduce the macOS CI job:** configure `build/ci15` with Homebrew Clang, `-DCMAKE_BUILD_TYPE=Release -DCMAKE_OSX_DEPLOYMENT_TARGET=15.0 -DATLAS_ENABLE_TESTING=ON -DATLAS_ENABLE_STANDALONE=ON`, build, and run `ctest --test-dir build/ci15`. Expected: 7 of 7.
- [ ] **Step 5: Check both compile-rejection scripts with `g++-16`.** Expected: exit 0. The full GCC run happens in the Ubuntu CI job.
- [ ] **Step 6: Commit** `docs: describe session queries`, drop `test_atlas_p2`, and delete the build directories this plan created.
