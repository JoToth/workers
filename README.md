# Workers

**Workers** is a portable C++20 worker-thread and message-queue library with optional multinode connectors.

**Release status:** experimental, with a stable-feeling core API for thread-pool and queue usage.

## Highlights

- C++20 thread pool with explicit shutdown
- blocking MPMC queue with stop-token-aware blocking pop
- move-only task submission
- sticky worker routing through validated `WorkerHandle`
- optional multinode layer with `inproc`, TCP, and MQTT extension points
- tests, stress tests, coverage, examples, and Doxygen-ready comments

## Quick example

```cpp
#include <Workers/worker/thread_pool.hpp>
#include <atomic>

int main() {
  using namespace Workers::Worker;

  ThreadPool pool;
  std::atomic<int> hits{0};

  auto worker = pool.try_get_worker(0);
  if (worker) {
    pool.submit_to(*worker, [&] {
      auto id = current_worker_id();
      if (id && *id == worker->id()) {
        hits.fetch_add(1, std::memory_order_relaxed);
      }
    });
  }

  pool.close();
}
```

## Build

### Dev

```bash
cmake --preset dev
cmake --build --preset dev -j
```

### Tests

```bash
cmake --preset tests
cmake --build --preset tests -j
ctest --preset tests
```

### Coverage

```bash
cmake --preset coverage
cmake --build --preset coverage -j
cmake --build --preset coverage --target coverage
```

### Benchmarks

```bash
cmake --preset bench
cmake --build --preset bench -j
```

## Install

```bash
cmake --preset release
cmake --build --preset release -j
cmake --install build/release --prefix <install-prefix>
```

Consumers can then use `find_package(Workers CONFIG REQUIRED)`.

## Documentation

Start with [docs/index.md](docs/index.md).

Useful entry points:
- [Getting started](docs/getting_started.md)
- [ThreadPool API](docs/api/worker_thread_pool.md)
- [Blocking queue API](docs/api/queue_blocking.md)
- [Multinode factories](docs/api/multinode_factories.md)
- [Public API stability](docs/public/stability.md)

## Cleanup

```bash
cmake -P tools/prune.cmake
```

For non-preset build trees, run `clean-all` in that build directory as well.

## Optional CLI

The core `Workers` library does not parse command-line arguments and does not depend on CLI tooling.
An optional `workers_cli` executable can be built with `argtree`, a header-only hierarchical CLI parser.

- Enable it with `-DWORKERS_BUILD_CLI=ON`
- Either vendor `argtree` under `third_party/argtree/include/argtree/argtree.hpp`
- Or configure with `-DWORKERS_FETCH_ARGTREE=ON` to fetch it through `cppdeps` at configure time
- The `argtree` dependency is declared in `deps.cmake` and pinned to tag `v0.1`
- The default cppdeps bootstrap tag is `v1.0` and can be overridden with `-DWORKERS_CPPDEPS_TAG=<tag-or-commit>`

Example:

```bash
cmake -S . -B build -DWORKERS_BUILD_CLI=ON -DWORKERS_FETCH_ARGTREE=ON
```

This keeps the library target dependency-light while still allowing repo tooling to use a richer CLI. `cppdeps` writes its lockfile inside the build tree as `deps.lock.cmake`.
