# Testing

Workers uses Catch2 v3 and independent CTest contract executables. The normal
preset is a core development test run, not full release qualification.

```bash
cmake --preset tests
cmake --build --preset tests --parallel 16
ctest --preset tests
```

For the optional process, isolation and transport tests, use a configured Linux
host as described in [host setup](host_setup.md). The independent qualification
CMake driver builds its own gate configurations.

```bash
cmake --preset qualification -DWORKERS_QUALIFICATION_JOBS=16
cmake --build --preset qualification --target qualification-all
```

See [target reference](../tests/qualification/README.md) for individual gates,
[acceptance](acceptance.md) for the required evidence, and [coverage](coverage.md)
for the production coverage contract. A failed gate returns a nonzero exit
status. Missing mandatory kernel facilities are not passing skips.

## Focused tests

List the registered CTest cases in an existing configured test build:

```bash
ctest --test-dir build/tests -N
ctest --test-dir build/tests --output-on-failure -R '^workers_tests$'
```

Test executables are normally under `build/tests/out/tests/`. CTest applies
per-test timeouts where specified in the corresponding CMakeLists.txt. A
focused run or standalone native process diagnostic is not full qualification.
See [test layout](../tests/README.md) for native process diagnostics and stress.

## Cleanup and evidence

```bash
cmake --build build/tests --target clean
# Extended cleanup for this build:
cmake --build build/tests --target clean-all
```

The full qualification driver uses compact mode by default and retains gate
reports. Copy reports to durable storage before removing build directories.
The `release-environment` target checks pre-provisioned prerequisites without
running qualification or fetching dependencies; see [host setup](host_setup.md).
