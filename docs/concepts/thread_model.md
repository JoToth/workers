# Thread model

## Worker count

`Workers::Worker::ThreadPool` creates:

`logical_cpu_count() * THREADS_PER_CPU_CORE` worker threads (minimum 1).

`THREADS_PER_CPU_CORE` is a compile definition (defaults to 1).

## Pinning

Thread pinning is optional and controlled via `ThreadPoolOptions::pin_threads`.

Pinning is best-effort:
- On Windows it uses `SetThreadAffinityMask`
- On Linux it uses `pthread_setaffinity_np`
- On other platforms it is a no-op

## Sticky scheduling

Sticky scheduling routes tasks to a specific worker queue. This is useful for cache locality, especially when threads are pinned.

See:
- [ThreadPool API](../api/worker_thread_pool.md)
