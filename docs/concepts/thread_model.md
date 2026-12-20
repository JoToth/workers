# Thread model

`Workers::Worker::ThreadPool` creates an exact positive `thread_count`, or
`max(1, logical_cpu_count() * THREADS_PER_CPU_CORE)` when it is zero.
`THREADS_PER_CPU_CORE` defaults to 1 in `Workers/config.hpp`. The direct
Workers service has a separate default of one lane and 64 outstanding tasks.

## Pinning and scheduling

The optional legacy `pin_threads` flag performs best-effort Linux affinity via
`pthread_setaffinity_np`. Explicit `ThreadPoolOptions::affinity` is a distinct,
mandatory ordered CPU mapping; construction verifies each lane's mask or fails.
A strict sticky target stays on its lane; preferred targeting permits stealing.
Priorities order queued tasks within a lane, not running tasks. See the
[ThreadPool API](../api/worker_thread_pool.md) and
[thread pool internals](../internal/thread_pool_internals.md).
