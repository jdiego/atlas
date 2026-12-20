# C++26 Baseline Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Build Atlas, its tests and every program that uses it as C++26, and stop older compilers early with one clear message.

**Architecture:** Every `cxx_std_23` and `-std=c++23` becomes C++26. Two guards carry the same message. One runs at configure time: `cmake/CompilerBaseline.cmake` compiles a structured binding pack. The other is in the public headers: `include/atlas/detail/baseline.hpp` checks the feature-test macro. The Linux CI jobs move to `ubuntu-26.04` with `g++-16` and Boost 1.83.

**Tech Stack:** CMake ≥ 3.25, GCC 16, Clang 21, Apple Clang 21, boost.ut 2.3.1, GitHub Actions.

**Spec:** `docs/specs/SPEC-0008-cpp26-baseline.md`. It lands before step 4 (views) of SPEC-0006. Work on a branch `feat/cpp26-baseline` cut from `main` after the PR that adds SPEC-0008 is merged.

## Global Constraints

- Minimum compilers: GCC 16, Clang 21, Apple Clang 21. CMake 3.25, Boost 1.83 and libpq 18 stay the minimums.
- Both guards print exactly this message: `Atlas requires a C++26 compiler with structured binding packs: GCC 16, Clang 21 or Apple Clang 21, or newer.`
- The header guard tests `__cpp_structured_bindings >= 202411L`.
- Linux CI uses `ubuntu-26.04`, `gcc-16`/`g++-16` and `libboost1.83-all-dev`. macOS CI does not change.
- No existing code is rewritten to use other C++26 features.
- Don't run `make fix-format`; it reformats the whole repo. The edit hook formats C++ files.
- Local builds need `PKG_CONFIG_PATH=/opt/homebrew/opt/postgresql@18/lib/postgresql/pkgconfig` and `CPM_SOURCE_CACHE=~/.cache/cpm`.

## Facts established while planning

- On this machine, Apple Clang 21, Homebrew Clang 23 and `g++-16` all compile a structured binding pack with `-std=c++26`.
- Clang defines `__cpp_structured_bindings` as `202411L` even with `-std=c++23`, where it accepts packs as an extension. GCC 16 defines `201606L` in C++23 mode. So the header guard is a feature check, not a standard check. Its test fakes an old compiler with `-U__cpp_structured_bindings -D__cpp_structured_bindings=201606L`, which works on all three compilers. Clang also warns `-Wbuiltin-macro-redefined`, which is harmless here.
- The `ubuntu:26.04` image provides `g++-16` (16-20260322), `libboost1.83-all-dev` (1.83.0), `libboost-all-dev` (1.90), `libpq-dev` (18.7) and `cmake` (4.2.3).
- No public header is included by all the others. These eight include no other Atlas header, and every other public header reaches at least one of them: `detail/type_utils.hpp`, `pg/error.hpp`, `pg/types.hpp`, `postgres/sql_command.hpp`, `query/source.hpp`, `schema/constraints.hpp`, `schema/identifier.hpp`, `schema/type_traits.hpp`.
- SPEC-0008 names every place that pins C++23 or GCC 14, including those found while planning: `.github/workflows/documentation.yaml`, which runs on release tags and configures Atlas with GCC 14, so the configure guard would break it; `standalone/CMakeLists.txt` and `benchmark/CMakeLists.txt`; and the Makefile's `cppcheck --std=c++23`. This plan moves all of them.

## Review Focus

1. **Someone on GCC 14 or 15 configures Atlas.** They expect a failure at configure time with the message above, not a template error. Task 2 covers the message path. Task 4 runs the real probe on GCC 14, once.
2. **A program uses an installed Atlas with a compiler that lacks the feature.** It should fail on the first Atlas header it includes, whichever that is. Task 3 checks each of the eight leaf headers.
3. **Atlas is added to another project with `add_subdirectory` or CPM, and that project sets `CMAKE_CXX_STANDARD 23`.** The configure probe must still test C++26, and `cxx_std_26` on the target must still raise the standard. Task 2's probe sets the standard itself, inside a `block()`.
4. **The compile-fail tests still pass `-std=c++23`.** Then every valid case would be built in the wrong mode. Task 1 moves `compile_cases.cmake` to `-std=c++26`.
5. **Boost 1.83 does not compile with GCC 16 in C++26 mode.** Then the spec's fallback applies. Task 4 runs the Ubuntu 26.04 build in a container before pushing.

---

### Task 1: Build everything as C++26

**Files:**
- Modify: `CMakeLists.txt:208`, `CMakeLists.txt:231`: `cxx_std_23` → `cxx_std_26`
- Modify: `cmake/StandardSettings.cmake:48`: `set(CMAKE_CXX_STANDARD 26)`
- Modify: `test/CMakeLists.txt:56`, `test/cmake/installed-consumer/CMakeLists.txt:27`, `standalone/CMakeLists.txt:35`, `benchmark/CMakeLists.txt:3`: `cxx_std_26`
- Modify: `test/cmake/compile_cases.cmake:17`: `-std=c++26`
- Modify: `Makefile:90`: `cppcheck --std=c++26`
- Create: `test/src/baseline_test.cpp`

**Interfaces:**
- Produces: `compile_case(name)` in `compile_cases.cmake` compiles with `-std=c++26`, then the flags in the variable `ATLAS_CASE_FLAGS`, a list that is empty unless set. Task 3 sets it.

- [ ] **Step 1: Write the failing test** `test/src/baseline_test.cpp`

```cpp
static_assert(__cplusplus > 202302L, "the test suite must build as C++26");

namespace {
struct three { int a; int b; int c; };
template <class T> constexpr auto count_members() -> std::size_t {
    auto [... members] = T{};
    return sizeof...(members);
}
} // namespace

"a structured binding pack counts an aggregate's members"_test = [] {
    expect(count_members<three>() == 3_ul);
};
```

Wrap the test in a `ut::suite<"AtlasTestSuite">` the way `version_test.cpp` does, and include `<boost/ut.hpp>` and `<cstddef>`.

- [ ] **Step 2: Run it to see it fail**

Run: `cmake --preset dev && cmake --build --preset dev --target atlas_test_suite`
Expected: the build fails on `the test suite must build as C++26`.

- [ ] **Step 3: Change every `cxx_std_23`, `-std=c++23` and `--std=c++23` listed above to 26.** Add `${ATLAS_CASE_FLAGS}` to the `compile_case` command, after `-DATLAS_CASE=${name}`.

- [ ] **Step 4: Run the whole suite**

Run: `rm -rf build/dev && cmake --preset dev && cmake --build --preset dev && ctest --preset dev`
Expected: all tests pass, including `atlas_rejects_invalid_mappings`, `atlas_rejects_invalid_queries` and `atlas_installed_consumer_contract`. Then `git grep -nE 'cxx_std_23|c\+\+23' -- ':!docs'` prints nothing.

- [ ] **Step 5: Commit** with the message `build: compile Atlas and its tests as C++26`.

### Task 2: Stop at configure time on a compiler without structured binding packs

**Files:**
- Create: `cmake/CompilerBaseline.cmake`
- Modify: `CMakeLists.txt`: `include(cmake/CompilerBaseline.cmake)` right after `include(cmake/StandardSettings.cmake)` (line 46), before any CPM dependency is fetched.
- Modify: `test/CMakeLists.txt`: add the test `atlas_configure_rejects_old_compiler` inside `if(NOT TEST_USE_INSTALLED_VERSION)`.
- Create: `test/cmake/check_configure_baseline.cmake`
- Modify: `README.md:3`, `README.md:22`; `CLAUDE.md:7`, `CLAUDE.md:11`

**Interfaces:**
- Produces: the cache variable `ATLAS_HAS_STRUCTURED_BINDING_PACKS`, which `check_cxx_source_compiles` sets. Presetting it to `0` skips the probe, and the test relies on that.

- [ ] **Step 1: Write the failing test** `test/cmake/check_configure_baseline.cmake`. It runs `${CMAKE_COMMAND} -S ${ATLAS_SOURCE_DIR} -B ${ATLAS_PROBE_BINARY_DIR} -DATLAS_HAS_STRUCTURED_BINDING_PACKS=0 -DATLAS_ENABLE_TESTING=OFF -DATLAS_ENABLE_STANDALONE=OFF`, with the parent's compiler. It fails unless configure exits non-zero **and** its output contains `Atlas requires a C++26 compiler with structured binding packs`. Remove `ATLAS_PROBE_BINARY_DIR` before configuring. Register it in `test/CMakeLists.txt` with `ATLAS_SOURCE_DIR=${CMAKE_CURRENT_LIST_DIR}/..`, `ATLAS_PROBE_BINARY_DIR=${CMAKE_BINARY_DIR}/package-contract/baseline-probe` and `ATLAS_CXX_COMPILER=${CMAKE_CXX_COMPILER}`.

- [ ] **Step 2: Run it to see it fail**

Run: `cmake --preset dev && ctest --preset dev -R atlas_configure_rejects_old_compiler --output-on-failure`
Expected: FAIL, because configure succeeds.

- [ ] **Step 3: Write `cmake/CompilerBaseline.cmake`.** Inside `block()`, set `CMAKE_CXX_STANDARD 26` and `CMAKE_CXX_STANDARD_REQUIRED ON`. Then run `check_cxx_source_compiles` into `ATLAS_HAS_STRUCTURED_BINDING_PACKS` on this probe:

```cpp
struct three { int a; int b; int c; };
template <class T> constexpr auto count_members() { auto [... members] = T{}; return sizeof...(members); }
static_assert(count_members<three>() == 3);
int main() {}
```

After `endblock()`, if the variable is false, stop with `message(FATAL_ERROR "<the Global Constraints message>")`.

- [ ] **Step 4: Run the test, and configure once without presetting the variable**

Run: `ctest --preset dev -R atlas_configure_rejects_old_compiler --output-on-failure`, then `rm -rf build/dev && cmake --preset dev 2>&1 | grep ATLAS_HAS_STRUCTURED_BINDING_PACKS`
Expected: the test passes, and configure prints `Performing Test ATLAS_HAS_STRUCTURED_BINDING_PACKS - Success`.

- [ ] **Step 5: Update the docs.**
  - `README.md:3`: "modern C++26 ORM".
  - `README.md:22`: "a C++26 compiler (GCC 16, Clang 21 or Apple Clang 21, or newer);".
  - `CLAUDE.md:7`: "async C++26 client library".
  - `CLAUDE.md:11`: "a C++26 compiler (GCC 16 / Clang 21 / Apple Clang 21+)".

- [ ] **Step 6: Commit** with the message `build: reject compilers without structured binding packs at configure time`.

### Task 3: Stop in the public headers on a compiler without the feature

**Files:**
- Create: `include/atlas/detail/baseline.hpp`
- Modify: the eight leaf headers listed under "Facts established while planning", so each includes `"atlas/detail/baseline.hpp"`
- Create: `test/cmake/baseline/headers.cpp`, `test/cmake/check_cpp26_baseline.cmake`
- Modify: `test/CMakeLists.txt`: add the test `atlas_requires_cpp26` beside `atlas_rejects_invalid_queries`, in the same `Clang|GNU` block and with the same arguments

**Interfaces:**
- Consumes: `ATLAS_CASE_FLAGS` from Task 1.
- Produces: `include/atlas/detail/baseline.hpp`. A future public header that includes no other Atlas header must include it too. Add that sentence as a comment at the top of the file.

- [ ] **Step 1: Write the failing test.**
  - In `headers.cpp`, `ATLAS_CASE` picks one of the eight leaf headers to include. Name the cases `type_utils`, `pg_error`, `pg_types`, `sql_command`, `query_source`, `schema_constraints`, `schema_identifier` and `schema_type_traits`. A ninth case, `all`, includes all eight.
  - `check_cpp26_baseline.cmake` sets `ATLAS_CASES_SOURCE` and includes `compile_cases.cmake`.
  - With `ATLAS_CASE_FLAGS` empty, it calls `expect_accepted(all)`.
  - It then sets `ATLAS_CASE_FLAGS` to `-U__cpp_structured_bindings;-D__cpp_structured_bindings=201606L` and calls `expect_rejected(<case> "Atlas requires a C++26 compiler with structured binding packs")` for each of the eight headers.
  - It ends with `report_cases()`.

- [ ] **Step 2: Run it to see it fail**

Run: `cmake --preset dev && ctest --preset dev -R atlas_requires_cpp26 --output-on-failure`
Expected: FAIL, with eight lines of the form `<case>: compiled, but should have been rejected`.

- [ ] **Step 3: Write `baseline.hpp`.** Use `#if !defined(__cpp_structured_bindings) || __cpp_structured_bindings < 202411L`, then `#error "<the Global Constraints message>"`. Include it from the eight leaf headers.

- [ ] **Step 4: Run the new test and the suite**

Run: `cmake --build --preset dev && ctest --preset dev`
Expected: all tests pass, including `atlas_requires_cpp26` and `atlas_installed_consumer_contract`. The installed package now ships `detail/baseline.hpp` and compiles it.

- [ ] **Step 5: Commit** with the message `feat: reject compilers without structured binding packs in the public headers`.

### Task 4: Move Linux CI to Ubuntu 26.04 with GCC 16 and Boost 1.83

**Files:**
- Modify: `.github/workflows/ubuntu.yml`, `.github/workflows/standalone.yml`, `.github/workflows/install.yml`, `.github/workflows/documentation.yaml`

**Interfaces:** none.

- [ ] **Step 1: Edit the four workflows.**
  - Change `runs-on: ubuntu-24.04` to `ubuntu-26.04`.
  - Change `gcc-14 g++-14` to `gcc-16 g++-16`, in the installs and in `-DCMAKE_C_COMPILER`/`-DCMAKE_CXX_COMPILER`.
  - Rename steps called "Install GCC 14" to "Install GCC 16".
  - In `ubuntu.yml`, `standalone.yml` and `install.yml`, change `libboost-all-dev` to `libboost1.83-all-dev`.
  - Keep the PGDG setup in `ubuntu.yml` and `install.yml`. If the PGDG script does not support Ubuntu 26.04, stop and ask before you drop it. Ubuntu's own `libpq-dev` is 18.7, so dropping it would be possible, but it differs from the spec.

- [ ] **Step 2: Reproduce the Linux build before pushing.** Run it in the background, with output to a file. This is the evidence for the spec's Boost 1.83 risk.

```bash
docker run --rm -v "$PWD":/src -w /src ubuntu:26.04 bash -c '
  apt-get update -qq && apt-get install -y -qq gcc-16 g++-16 libboost1.83-all-dev libpq-dev pkg-config cmake git >/dev/null &&
  cmake -S . -B /tmp/b -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=gcc-16 -DCMAKE_CXX_COMPILER=g++-16 -DATLAS_ENABLE_TESTING=ON -DATLAS_ENABLE_STANDALONE=ON &&
  cmake --build /tmp/b -j4 && ctest --test-dir /tmp/b --output-on-failure'
```

Expected: the build succeeds and every test passes. With `ATLAS_TEST_CONNINFO` unset, the tests that need a server skip themselves. If Boost 1.83 fails to compile, stop. The spec's fallback, a minimum of Boost 1.88, changes the spec, the README and CLAUDE.md, so it needs the user's decision.

- [ ] **Step 3: Show the configure guard failing on a real GCC 14.** Run it once by hand and keep the output for the PR body.

```bash
docker run --rm -v "$PWD":/src -w /src ubuntu:24.04 bash -c '
  apt-get update -qq && apt-get install -y -qq g++-14 cmake libboost-all-dev libpq-dev pkg-config >/dev/null &&
  cmake -S . -B /tmp/b -DCMAKE_CXX_COMPILER=g++-14 -DATLAS_ENABLE_TESTING=OFF -DATLAS_ENABLE_STANDALONE=OFF 2>&1 | tail -5'
```

Expected: `Performing Test ATLAS_HAS_STRUCTURED_BINDING_PACKS - Failed`, then the message from Global Constraints.

- [ ] **Step 4: Commit** with the message `ci: build on Ubuntu 26.04 with GCC 16 and Boost 1.83`. Push and open the PR. Its body includes the outputs from steps 2 and 3, and says that `documentation.yaml` runs only on tags, so this PR's CI doesn't exercise it.

- [ ] **Step 5: Check the PR's CI.** All of Ubuntu, standalone, install and macOS must pass. This run is the spec's evidence that Boost 1.83 builds with GCC 16 in C++26 mode.
