# Tests

## Main test target

```bash
cmake --preset tests
cmake --build --preset tests -j
ctest --preset tests
```

## Stress executable

```bash
cmake -S . -B build/stress -DWORKERS_BUILD_TESTS=ON -DWORKERS_BUILD_STRESS=ON
cmake --build build/stress -j
```

`workers_tests` contains the normal unit/integration suite. `workers_stress` is built optionally and is not registered with CTest by default.
