# Testing

Workers uses a minimal CppTest-compatible runner (vendored under `third_party/cpptest`).

## Run tests

### Preset workflow

```bash
cmake --preset tests
cmake --build --preset tests -j
ctest --preset tests
```

### Manual workflow

```bash
cmake -S . -B build/manual-tests -DCMAKE_BUILD_TYPE=Debug -DWORKERS_BUILD_TESTS=ON
cmake --build build/manual-tests -j
ctest --test-dir build/manual-tests --output-on-failure -V
```

## Run the test binary directly

The exact executable suffix depends on platform.

Typical locations:
- preset build: `build/tests/out/tests/`
- manual build: `build/manual-tests/out/tests/`

## Watchdog

The test runner includes a watchdog that aborts the run if it exceeds a timeout to avoid infinite hangs.

Set the timeout in milliseconds:

```bash
export WORKERS_TEST_WATCHDOG_MS=60000
```

## Stress tests

Some stress suites are gated by `WORKERS_ENABLE_STRESS_TESTS=ON`.

See `tests/system_*.cpp`.

## Heavy math system tests (π and e)

These tests model **virtual workers** (tasks) mapped onto the OS worker pool and are intended for performance and contention validation.

Enable at configure time:

```bash
cmake -S . -B build/manual-heavy -DWORKERS_BUILD_TESTS=ON -DWORKERS_ENABLE_HEAVY_MATH_TESTS=ON
cmake --build build/manual-heavy -j
```

Runtime parameters (environment variables):
- `WORKERS_VWORKERS` (default 1000; set to 10000 for the full run)
- `WORKERS_ITERS_PER_VWORKER` (default 2000; set to 100000 for the full run)
- `WORKERS_CHUNK` (default 10000)
- `WORKERS_TEST_WATCHDOG_MS` (increase for heavy runs)

Example full run:

```bash
export WORKERS_VWORKERS=10000
export WORKERS_ITERS_PER_VWORKER=100000
export WORKERS_CHUNK=10000
export WORKERS_TEST_WATCHDOG_MS=300000
ctest --test-dir build/manual-heavy -VV
```

## Cleanup after test and stress runs

Use native clean for normal rebuilds:

```bash
cmake --build build/tests --target clean
```

Use `clean-all` before committing or packaging to also remove generated coverage and documentation artifacts:

```bash
cmake --build build/tests --target clean-all
```
