# ThreadPool internals

This page describes implementation details of `Workers::Worker::ThreadPool`.

## Worker layout

Workers creates:

`logical_cpu_count() * THREADS_PER_CPU_CORE`

worker threads. If pinning is enabled, workers are pinned round-robin to logical CPUs.

## Queues

Each worker owns a local queue (currently a blocking MPMC queue). Local queues are preferred for cache locality.

A light work-steal pass may occur when a worker becomes idle.

## Stop / shutdown

Threads use `std::jthread` so destruction requests stop automatically.

Important: shutdown must:
1. request stop
2. notify blocked waits
3. allow thread join

If the notify comes before stop is visible, a thread can miss wake-ups and hang.

## Testing hooks

For deterministic tests, ThreadPool exposes a thread-local worker id accessor:

`Workers::Worker::current_worker_id()` (runtime context observer, not a `ThreadPool` member)

This is **public for tests and diagnostics**, but not meant as a scheduling API.

See:
- [Thread model](../concepts/thread_model.md)
- [ThreadPool API](../api/worker_thread_pool.md)
