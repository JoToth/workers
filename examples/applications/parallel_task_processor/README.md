# Parallel Task Processor

Standalone C++20 demonstration of the installed Workers 1.0.0 core package.
The program computes the sum of squares of integers 1 through N, validates
exactly-once execution and demonstrates ordinary round-robin and sticky routing.

## Build and run

From this directory, using an already installed Workers core package:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=/path/to/workers/install
cmake --build build
ctest --test-dir build --output-on-failure
./build/parallel_task_processor --tasks 8
./build/parallel_task_processor --tasks 17 --pin
```

`--tasks N` is required (1–100000); `--pin` is optional. Unknown, duplicated,
missing or malformed options exit 2 with usage on stderr before creating a pool.
Execution/verification errors exit 1. Successful execution exits 0.

Example output for eight tasks (worker count and affinity observations vary):

```text
Workers: 8
tasks=8 completed=8 checksum=204 sticky_completed=4 rejected_after_close=1 affinity_requested=0
affinity_single_cpu_observations=0
```

## Architecture and verification

- Main thread constructs `ThreadPool` with stealing disabled, submits odd inputs
  via `submit` (round-robin) and even inputs via `submit_to` (worker 0).
- Each task calculates its square, reads `current_worker_id()` and its Linux
  affinity mask, then records actual results under a mutex. Routing, per-input
  visit counts and the independent closed-form sum are verified, not assumed.
- `close()` rejects new work while existing tasks drain. A condition variable
  waits up to ten seconds for completion after submission; the pool is destroyed
  and joins its threads before result storage is inspected or released. There
  is no fixed sleep. This is not a hard real-time deadline on thread joining.
- `--pin` requests best-effort pinning. `affinity_single_cpu_observations`
  counts tasks observing a one-CPU mask (including inherited masks without
  `--pin`), not confirmed pinning operations. Zero is valid on restricted hosts. Affinity is not a security/isolation boundary.

For the fresh installed-package regression suite, use the repository-root CMake
`audit-examples` target (configure with `cmake --preset qualification` first).
See [qualification status](../../../docs/candidate_status.md).
