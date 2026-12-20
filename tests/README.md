# Tests

Use CMake/CTest from the repository root. See [testing](../docs/testing.md) and
[qualification targets](qualification/README.md) for the full gate sequence.

```bash
cmake --preset qualification -DWORKERS_QUALIFICATION_JOBS=16
cmake --build --preset qualification --target coverage
```

The coverage target enforces 100% of executable production source lines plus
missing-gcda checks. Full qualification includes separate sanitizer, stress,
release and supplemental checks; a developer test preset is not equivalent.

## Standalone native process diagnostics

When Catch2 v3 is unavailable, existing standalone process contracts can be
built with `WORKERS_BUILD_NATIVE_PROCESS_TESTS=ON` and
`WORKERS_ENABLE_PROCESS_RUNTIME=ON`. The default is OFF. This does not enable
or replace the Catch2 process suites. Full release and coverage gates require
the complete configured test inventory, dependencies and kernel tests.

## Stress

```bash
cmake --preset qualification -DWORKERS_QUALIFICATION_JOBS=16 -DWORKERS_QUALIFICATION_SOAK_ITERATIONS=30
cmake --build --preset qualification --target stress-smoke
cmake --build --preset qualification --target stress-soak
```

The smoke gate repeats each isolated stress target twice; the soak gate repeats
each at least 30 times, after its normal regression suite. The queue/thread pool
and process lifecycle stress executables are `workers_stress` and
`workers_process_lifecycle_stress`. They are not benchmarks. The lifecycle test
checks repeated sessions, concurrent requests, shutdown and exit, descriptor
counts and absence of unreaped children in its dedicated test process.

The shell and native helpers in `qualification/` and `release/` are internal
implementation details. Use the CMake qualification targets instead of invoking
individual helpers. The independent installed-library integration fixture lives
in `deployment/`; it is not an installed Workers daemon.
