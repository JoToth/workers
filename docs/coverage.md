# Coverage

Coverage is supported for GCC/Clang via `lcov` + `genhtml`.

## Preset workflow

```bash
cmake --preset coverage
cmake --build --preset coverage -j
cmake --build --preset coverage --target coverage
```

HTML report:

`build/coverage/coverage/html/index.html`

## Manual workflow

```bash
cmake -S . -B build/manual-cov -DWORKERS_BUILD_TESTS=ON -DWORKERS_ENABLE_COVERAGE=ON
cmake --build build/manual-cov -j
cmake --build build/manual-cov --target coverage
```

HTML report:

`build/manual-cov/coverage/html/index.html`

## Scope

The coverage target is configured to include **only the library**:

- `src/*`
- `include/Workers/*`

System headers, third-party code, and tests are excluded.

## Library-only coverage

The `coverage` target is configured to report coverage for the **Workers library only** (sources under `src/` and public headers under `include/Workers/`). Toolchain and third-party files are excluded by using `lcov --base-directory` and `lcov --extract`.

## Cleanup

Coverage artifacts under the build tree are removed by native clean:

```bash
cmake --build build/coverage --target clean
```

To also remove any leaked coverage byproducts from the source tree, use:

```bash
cmake --build build/coverage --target clean-all
```
