# ThreadPool

Namespace: `Workers::Worker`

Header: `Workers/worker/thread_pool.hpp`

## Synopsis

```cpp
namespace Workers::Worker {
  struct ThreadPoolOptions {
    bool pin_threads = false;
    bool prefer_cache_local = true;
    bool enable_steal = true;
  };

  std::optional<std::size_t> current_worker_id() noexcept;

  class ThreadPool {
  public:
    explicit ThreadPool(ThreadPoolOptions options = {});
    ~ThreadPool();

    std::size_t worker_count() const noexcept;
    bool accepting() const noexcept;

    std::optional<WorkerHandle> try_get_worker(std::size_t worker_id) const noexcept;
    template <class F> bool submit(F&& task);
    template <class F> bool submit_to(WorkerHandle worker, F&& task);

    void close() noexcept;
    void request_stop() noexcept;
  };
}
```

## Semantics

### Worker count

`worker_count()` equals `logical_cpu_count() * THREADS_PER_CPU_CORE` (minimum 1).

### Task execution

- `submit()` distributes tasks round-robin across worker queues and accepts any callable invocable as `void()`, including move-only callables.
- `try_get_worker()` validates a worker index and returns an opaque handle.
- `WorkerHandle::id()` returns the stable worker id represented by that handle and is useful for diagnostics and log correlation.
- `submit_to()` routes a task to a specific worker queue (sticky scheduling).
- `submit()` and `submit_to()` return `false` once the pool stops accepting work.

### Shutdown

The pool has two explicit shutdown modes:

- `close()`: stop accepting new tasks and close worker queues. Already queued tasks may still drain.
- `request_stop()`: stop accepting new tasks, request stop on all worker threads, and wake blocked pops.

Destroying the pool is equivalent to calling `request_stop()`. The destructor then blocks until all workers exit.

### Runtime context

- `current_worker_id()` returns the current running worker-context id for the calling thread, if any.
- This is a runtime observer over thread-local execution context and is not tied to a particular `ThreadPool` object.
- When called outside a worker thread, it returns `std::nullopt`.

### Thread safety

- `submit()`, `submit_to()`, `close()`, and `request_stop()` are thread-safe.
- `accepting()` is thread-safe and reports whether new work may still be accepted.
- The provided task must be callable and should not throw across the boundary.

## See also

- [Thread model](../concepts/thread_model.md)

## Related internal notes

- [ThreadPool internals](../internal/thread_pool_internals.md)
