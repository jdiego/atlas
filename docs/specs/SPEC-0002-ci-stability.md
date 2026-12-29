# SPEC-0002 — CI Stability

**Status:** Delivered
**Date:** 2026-07-28
**Areas:** ci
**Components:** test/cmake, .github/workflows
**Related:** SPEC-0003, SPEC-0008, SPEC-0014, SPEC-0016
**Supersedes:** None
**Tracking:** jdiego/atlas#15

---

## Context

Pull request #6 currently passes the standalone and installation workflows but
fails on macOS and Ubuntu:

- the macOS installed-consumer build crashes Apple Clang 17 while compiling the
  test suite with four concurrent jobs;
- the Ubuntu pool-recovery integration test reaches the shared 30-second
  coroutine watchdog;
- the Ubuntu installed consumer inherits Atlas maintainer warnings, causing a
  GCC standard-library diagnostic to fail its build under `-Werror`.

The correction must preserve strict checks for Atlas itself, keep the
installed-package contract meaningful, and avoid masking a pool recovery defect
by merely increasing time limits.

## Chosen Design

### Warning ownership

Compiler warnings and warnings-as-errors belong to the targets maintained in
this source tree. They will be applied privately to the Atlas library and its
test executable. They must not appear in the installed target's interface or
be imposed on downstream consumers.

The installed-consumer contract will assert this property so that future CMake
changes cannot accidentally export `-Werror` again.

### Installed-consumer build

The nested installed-consumer build will use a configurable job count with a
default of one. This contract validates packaging rather than build throughput,
so deterministic resource usage is more valuable than maximum parallelism. A
caller may explicitly select a higher value when appropriate.

The nested configure must also use the same C++ compiler selected by the parent
build. This matters when CI explicitly selects a non-default toolchain: without
propagation, the package contract silently falls back to the platform compiler
and no longer tests the configuration that the workflow requested.

The test will retain its existing 180-second outer timeout.

### Installed-consumer program

The contract builds a small consumer in `test/cmake/installed-consumer/`, not
the test suite. Compiling the suite made the contract's cost grow with every
test file: it reached 155 seconds on macOS with one job and 86 seconds on
Ubuntu with four, against the 180-second timeout, and Ubuntu had already timed
out once. The suite also compiled with the source tree's `src/` directory on its
include path, so it was not a strict check of the installed package.

The consumer knows Atlas only through `find_package`. Its contract is:

- every public header under `include/atlas/` in the source tree is present in
  the installed package;
- one translation unit includes every installed header, and a second one uses
  the runtime, so a header that does not compile from the package, or that
  defines something twice when two translation units include it, fails the
  build;
- without `ATLAS_TEST_CONNINFO` the program renders DDL and calls into the
  compiled library; with it, it also inserts, selects and removes one entity
  through `session` against PostgreSQL;
- the installed package configuration still requires libpq 18 or later.

Its cost grows with the public headers, not with the tests. The Install
workflow still compiles and runs the complete test suite against an installed
package, outside the 180-second limit.

### Pool recovery

The server-side termination test will continue to exercise the real PostgreSQL
18 connection path. The investigation will first determine whether the
30-second stall occurs while observing the terminated connection, reconnecting
the slot, acquiring it, or executing on the replacement.

The final test will wait for the pool's observable recovery condition within a
bounded deadline instead of sleeping for an assumed 500 milliseconds. The
global 30-second watchdog will remain unchanged. If investigation exposes an
implementation race, that race will be fixed at its source and covered by a
focused regression assertion.

## Alternatives Considered

### Increase the global coroutine budget

Rejected because the failing operation normally takes less than one second.
Increasing 30 seconds would lengthen CI while concealing a stalled recovery
path.

### Suppress GCC `-Warray-bounds`

Rejected because the diagnostic is emitted while compiling consumer code and
only becomes fatal because Atlas exports `-Werror`. Suppression would address
one compiler warning while preserving the incorrect package interface.

### Keep compiling the full suite and raise the job count or the timeout

Rejected (jdiego/atlas#25). The contract would need a larger budget each time
a test file is added, and a compiler with more jobs is what crashed Apple Clang
in the first place. The consumer program checks what the suite checked about
the package, at a cost that does not grow with the tests.

## Testing

- inspect the generated installed target and verify it contains no `-Werror`;
- run the installed-consumer contract with the default serial build;
- run the installed-consumer contract with and without `ATLAS_TEST_CONNINFO`,
  and against an unreachable server, which must fail rather than hang;
- run the pool recovery test repeatedly against PostgreSQL 18;
- build and run the complete development test suite;
- run the warnings-as-errors preset;
- run the ASan and TSan presets when supported locally;
- push the branch and verify the macOS, Ubuntu, standalone, and installation
  GitHub Actions workflows.

## Success Criteria

- no maintainer warning option is exported to installed consumers;
- the installed-consumer contract builds without compiler resource failures;
- the installed-consumer contract uses the parent's exact C++ compiler;
- pool recovery completes deterministically without raising the global test
  budget;
- all four GitHub Actions workflows pass.
