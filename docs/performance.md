# Performance notes

Workers targets low-latency execution.

## Recommendations

- Use sticky scheduling (`submit_to`) for cache locality when tasks share state.
- Prefer short tasks. If tasks block, consider a separate pool.
- Enable thread pinning if your environment allows it and you benefit from locality.

## Measuring

For meaningful latency numbers, measure:
- enqueue latency
- start latency
- completion latency
under realistic contention.

Stress tests are a correctness tool; they are not a benchmark. See the
[virtual-worker benchmark examples](performance/benchmarks.md) for the `bench` preset.

## Installed-library baseline

The installed-library baseline contract passed for both the earlier
development version and the reviewed v1.0.0 source. New runs report the
active source identity; previous measurements remain versioned evidence.

Run from the repository root on Linux with CMake, a C++20 compiler, OpenSSL 3 development files and GNU coreutils:

```sh
cmake --preset qualification
cmake --build --preset qualification --target audit-performance
```

`WORKERS_QUALIFICATION_JOBS` controls build parallelism (default 16). The runner builds and installs a fresh combined process + TLS Release package, then builds an independent consumer via `find_package(Workers CONFIG REQUIRED)`. It uses the repository's existing echo child as a private test fixture, not a public child SDK. No Catch2, cgroup delegation or production credentials are required. The measured transport is loopback-only; a fresh build may need network access for unresolved source dependencies. Do not deploy the bundled test keys. Coverage instrumentation is disabled in this **measurement build only**; the normal 100% production-line coverage gate is unchanged and remains mandatory in full qualification.

Each of eight steady-state paths is measured with a 64-byte and a 4096-byte binary body plus the fixed topic `bench`. Every path has 100 unrecorded warmups and 1000 recorded operations per repetition, with three independent batches. The thread pool is constructed once with default settings; the process, pool, and TLS session are established outside the corresponding measured steady-state batch. The mTLS connection workload is separate: two warmups and ten measured operations per repetition, including loopback TCP setup, both authenticated TLS handshakes, certificate loading, and channel teardown. In total: 51 batches and 48,030 measured operations.

| Workload | Timed operation |
| --- | --- |
| `blocking_queue` | Single-thread push, pop, payload check |
| `threadpool_roundtrip` | Submit a copied message, wait for a future, check response |
| `policy_dispatch` | Policy validation, callback and payload check |
| `policy_fifo` | Policy-aware enqueue and drain, verify metadata and payload |
| `process_ipc` | Round-trip to a real echo child, verify status, response ID and payload |
| `process_policy_fifo` | Direct process IPC, verified forwarding, FIFO drain and metadata/payload checks |
| `pool_policy_fifo` | Single-slot ProcessPool IPC, verified forwarding, FIFO drain and metadata/payload checks |
| `tls_policy_fifo` | Established mTLS over loopback TCP (TCP_NODELAY), frame send, replay/policy-aware enqueue and drain |
| `mtls_connect` | TCP setup, mutual authentication with CRL and peer-name checks, teardown |

Measurements use `steady_clock`; recorded durations have a 1 ns minimum for clock-resolution artifacts. Sample timing includes correctness checks and per-operation overhead, not logging or setup (except the explicitly measured connection workload). Throughput is operations divided by elapsed batch time, including per-sample timing and loop bookkeeping. Aggregate throughput divides total operations by summed elapsed batch time. p50/p95/p99 use nearest-rank percentiles over the pooled samples; `batches.tsv` also gives per-repetition statistics. The small connection sample set makes its tail percentiles particularly coarse. No performance threshold or latency guarantee is inferred from this baseline.

The report is saved even when a build, benchmark or report-validation stage fails. The supplemental audit archives the gate reports under `build/release-audit-reports/`. Each run retains `raw.tsv`, `batches.tsv`, configuration metadata, and logs in its own directory (raw/statistics are available when those stages succeed). The validator requires the complete fixed workload matrix, unique batches and sequential positive samples. Seven deterministic report-contract tests run before measuring. A ten-minute benchmark watchdog is a hang guard, not a performance threshold.

This is a serialized, single-producer, idle-loopback baseline, **not** saturation throughput, network deployment performance, a multi-core scaling study, a kernel isolation benchmark, or a full system qualification. The threadpool test includes promise/future overhead. Compare runs only with comparable CPU allocation, compiler, build flags, OS, OpenSSL, and load; timings depend on scheduling, CPU scaling and virtualization. Stress tests, sanitizers, kernel enforcement tests and 100% production-line coverage are separate mandatory qualification evidence.
