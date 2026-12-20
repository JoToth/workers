# Coverage

The full Linux release gate requires 100% executable production line coverage.
Use the CMake qualification driver, which builds and runs the required
process, TLS, MQTT and delegated cgroup test configuration:

```bash
cmake --preset qualification -DWORKERS_QUALIFICATION_JOBS=16
cmake --build --preset qualification --target coverage
```

For a fresh gate build, add `-DWORKERS_QUALIFICATION_CLEAN=ON` when configuring
the driver. Reports are written to `coverage-report/`:
`COVERAGE.md`, `gcov-summary.txt` and `uncovered-lines.tsv`. When qualification
runs in compact mode the reports are also copied into its retained evidence.

## Scope

The coverage report includes only `src/*` and `include/Workers/*`. System
headers, dependency code and tests are excluded. The independent missing-gcda
audit and CTest evidence are mandatory; unobserved counters and skipped kernel
tests cannot be treated as passes. Production header instantiations and
independent production fault fixtures are included in the union.

The original `coverage` configure preset remains available for instrumented
developer builds. A partial build or an MQTT-OFF measurement is diagnostic,
not release coverage. Use the qualification target to obtain the complete
release gate, not a separately generated HTML report.

## Cleanup

Native build clean removes the standard build products. The existing
`clean-all` target removes generated outputs in that build tree as well.
Full compact qualification preserves its report directories while discarding
completed disposable gate builds. See [testing](testing.md) and
[host setup](host_setup.md).
