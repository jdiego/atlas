# SPEC-0008 — C++26 Baseline

**Status:** Delivered
**Date:** 2026-12-20
**Areas:** build, ci
**Components:** CMakeLists.txt, cmake, test, standalone, benchmark, Makefile, .github/workflows, README.md, CLAUDE.md
**Related:** SPEC-0002, SPEC-0006, SPEC-0014, SPEC-0016
**Supersedes:** None
**Tracking:** jdiego/atlas#31

---

## Objective

Build Atlas, and every program that uses it, as C++26. SPEC-0006 counts the
members of a view with a structured binding pack:

```cpp
auto &[...members] = view;
static_assert(sizeof...(members) == sizeof...(Fields));
```

Structured binding packs are a C++26 feature, so Atlas needs that standard
before SPEC-0006's views can land.

## Starting point

- The library target asks for `cxx_std_23` in `CMakeLists.txt`, as
  `INTERFACE` for the header-only build and `PUBLIC` otherwise.
  `cmake/StandardSettings.cmake` sets `CMAKE_CXX_STANDARD 23` when the caller
  has not set one.
- The test suite, the installed-consumer test, the standalone program and the
  benchmark ask for `cxx_std_23` as well. The compile-fail tests pass
  `-std=c++23`, and `make check` runs cppcheck with `--std=c++23`.
- The Linux jobs (`ubuntu.yml`, `standalone.yml`, `install.yml`) run on
  `ubuntu-24.04` with `g++-14` and the distribution's Boost, 1.83.
  `documentation.yaml`, which runs on release tags, configures Atlas with
  `g++-14` on the same image. The macOS
  job runs on `macos-15` with Homebrew LLVM and Boost 1.90.
- The README asks for "a C++23 compiler". CLAUDE.md lists GCC 13 and
  Clang 16.
- Nothing checks the compiler's version or features at configure time.

Structured binding packs (P1061) first ship in GCC 16 and Clang 21. Apple Clang
21 accepts them with `-std=c++2c`. GCC 16 in C++23 mode accepts them only as an
extension, with a warning.

## Approaches

1. **Ubuntu 26.04 runner with its own `g++-16`** (chosen). GitHub's
   `ubuntu-26.04` runner is generally available, and GCC 16 is in Ubuntu
   26.04's archive. Ubuntu 26.04 defaults to Boost 1.90 but also ships
   `libboost1.83-all-dev`, so CI can keep testing the oldest Boost Atlas
   supports. That matters: Boost 1.83's coroutine cancellation has already
   caught a bug that the macOS job, on Boost 1.90, missed.
2. **Ubuntu 24.04 with GCC 16 from the `ubuntu-toolchain-r/test` PPA.** Keeps
   the current image and its Boost 1.83. The PPA holds unofficial test builds,
   and GitHub has already removed it from its runner images once.
3. **A `gcc:16` container.** Gives an exact compiler, but CI would have to get
   libpq 18 and Boost another way inside the container. That is more change
   than raising the standard needs.

## The build

- Every `cxx_std_23` becomes `cxx_std_26`: the library target (both branches),
  the test suite, the installed-consumer test, the standalone program and the
  benchmark. The compile-fail tests and `make check` move to C++26 as well.
  `CMAKE_CXX_STANDARD`
  defaults to 26.
- The minimum CMake rises from 3.25 to 3.30. CMake 3.25 knows the
  `cxx_std_26` feature but not the flag that puts a compiler in C++26 mode.
  That flag arrives per compiler: in 3.27 for Clang, 3.30 for GCC and 4.3 for
  Apple Clang (`Modules/Compiler/Clang.cmake`, `GNU.cmake` and
  `AppleClang-CXX.cmake` in CMake's sources). Atlas declares 3.30, the
  strictest of the Linux compilers. It does not declare 4.3 for everyone,
  because that would turn away GCC users on Ubuntu 26.04, whose own CMake is
  4.2. Apple Clang's higher floor is enforced by a configure check instead:
  when CMake cannot put the compiler in C++26 mode, configure stops and says
  to use a newer CMake.
- Configure fails on a compiler that cannot build Atlas, with a message that
  names the minimum compilers. The check compiles a small structured binding
  pack with `check_cxx_source_compiles` rather than comparing version numbers,
  so it holds for compilers this spec does not name.
- A public header checks `__cpp_structured_bindings >= 202411L` and stops with
  the same message. A program that uses an installed Atlas does not run
  Atlas's configure, so this is what tells it. *(Builder's call: which header;
  the one every public header already includes is the natural place.)*

## Supported toolchains

| Toolchain | Minimum |
|---|---|
| GCC | 16 |
| Clang | 21 |
| Apple Clang | 21 |
| CMake | 3.30; 4.3 with Apple Clang |
| Boost | 1.83 (unchanged, see Risks) |
| libpq | 18 (unchanged) |

## CI

- `ubuntu.yml`, `standalone.yml` and `install.yml` move to `ubuntu-26.04`,
  install `gcc-16 g++-16` and `libboost1.83-all-dev` from Ubuntu's archive, and
  pass `gcc-16` / `g++-16` to CMake. `ubuntu.yml` and `install.yml` keep the
  PGDG repository for libpq 18.
- The installed-consumer test configures with the parent build's compiler, as
  SPEC-0002 requires, so it picks up `g++-16` without a change of its own.
- `documentation.yaml` moves to `ubuntu-26.04` and `g++-16` too. Otherwise
  the configure check would stop the release documentation build.
- `macos.yml` does not change. Homebrew LLVM is newer than Clang 21.
- No job tests Boost 1.90 on Linux. The macOS job already covers 1.90.

## Documentation

- README: "a C++26 compiler (GCC 16, Clang 21 or Apple Clang 21 or newer)",
  and "modern C++23 ORM" becomes "modern C++26 ORM".
- CLAUDE.md: "async C++26 client library", and the build requirements list
  the minimum compilers in the table above.

## Delivery

One PR: the CMake changes, the two checks, the CI changes and the
documentation. It lands before step 4 (views) of SPEC-0006. Steps 1 to 3 of
SPEC-0006 do not depend on it.

This spec raises the baseline only. It does not rewrite existing code to use
other C++26 features; those come in when a spec needs them.

## Testing

- All CI jobs pass on the new toolchains. The PR's CI run is the evidence that
  Boost 1.83 builds with GCC 16 in C++26 mode.
- The installed-consumer test builds as C++26 against the installed package.
- The configure check is shown to fail, with its message, on a compiler that
  lacks the feature, such as GCC 14. *(Builder's call: if no CI job can host
  that cheaply, check it by hand once and put the output in the PR.)*

## Risks

- It is not confirmed that GCC 16 is preinstalled on the `ubuntu-26.04` image.
  The jobs install it with `apt` either way.
- If Boost 1.83 does not compile cleanly with GCC 16 in C++26 mode, the
  minimum Boost moves to 1.88, which Ubuntu 26.04 also ships, and the table
  above, the README and CLAUDE.md change with it.

## Breaking changes

Anyone who builds Atlas, or compiles against an installed Atlas, needs a C++26
compiler and a CMake from the table above. The library's API and behaviour do
not change.

## Deliberate exclusions

- Using other C++26 features in existing code (reflection, `std::execution`,
  contracts, pack indexing).
- Supporting older compilers through a C++23 fallback for views.
- Windows and MSVC, which Atlas does not support today.
- Changing the minimum Boost or libpq versions, unless the Boost risk above
  happens.
