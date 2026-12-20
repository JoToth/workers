# ThreadPool

Namespace: `Workers::Worker` (also available as `Workers::ThreadPool` via `Workers/Workers.hpp`)

Header: `Workers/worker/thread_pool.hpp`

## Synopsis

```cpp
namespace Workers::Worker {
  struct ThreadPoolOptions {
    bool pin_threads = false;
    bool prefer_cache_local = true;
    bool enable_steal = true;
    std::size_t thread_count = 0;
    std::size_t max_outstanding = 0;
    std::function<void(std::exception_ptr)> on_task_error;
    std::vector<std::size_t> affinity;
    bool steal_preferred_only = false;
  };

  std::optional<std::size_t> current_worker_id() noexcept;

  class ThreadPool {
  public:
    class WorkerHandle {
    public:
      std::size_t id() const noexcept;
      std::size_t index() const noexcept;
      // private construction; obtain from try_get_worker()
    };
    struct PushOptions {
      std::optional<WorkerHandle> worker;
      bool strict = true;
      Priority priority{Priority::normal};
      std::optional<std::uint64_t> routing_key;
    };
    explicit ThreadPool(ThreadPoolOptions options = {});
    ~ThreadPool();

    std::size_t worker_count() const noexcept;
    bool accepting() const noexcept;

    std::optional<WorkerHandle> try_get_worker(std::size_t worker_id) const noexcept;
    template <class F> bool submit(F&& task);
    template <class F> bool submit_to(WorkerHandle worker, F&& task);

    template <class F> bool push(F&& task);
    template <class F> bool push(const PushOptions& options, F&& task);
    bool drain();
    bool on_worker_thread() const noexcept;
    void close() noexcept;
    void request_stop() noexcept;
  };
}
```

## Semantics

### Worker count

With `thread_count == 0`, `worker_count()` equals `logical_cpu_count() * THREADS_PER_CPU_CORE` (minimum 1). A positive count is exact. A positive `max_outstanding` limits queued and running tasks together; zero preserves unbounded admission.

### Task execution

- `submit()` distributes tasks round-robin across worker queues and accepts any callable invocable as `void()`, including move-only callables.
- `try_get_worker()` validates a worker index and returns an opaque handle.
- `WorkerHandle::id()` returns the stable worker id represented by that handle and is useful for diagnostics and log correlation.
- `submit_to()` routes a task to a specific worker queue (sticky scheduling).
- `push(callable)` and options-first `push(options, callable)` use the same admission path. A strict worker target cannot be stolen; a preferred target may be stolen. Handles are tied to the owning pool.
- Options-first `push` also accepts `priority` (`low`, `normal`, `high`) and `routing_key` (64-bit integer). Priority orders waiting work within a lane with FIFO ties; no preemption or global order. A key maps to `key % worker_count()`, strict by default; `strict=false` permits best-effort stealing. Do not combine a worker handle and a routing key. `steal_preferred_only` restricts stealing to explicitly targeted preferred tasks; its default preserves standalone behavior.
- `affinity` is an explicit ordered CPU list: distinct entries, no more entries than worker count, cyclic lane mapping. On Linux construction verifies the kernel mask of each lane; invalid or unavailable affinity throws and rolls back all started lanes. The legacy `pin_threads` flag remains best effort when no list is provided. Affinity is not a sandbox and assumes no subsequent external changes to the lane CPU mask.
- Submission returns `false` on rejection, including a closed pool, invalid options or saturated configured capacity.
- `on_task_error`, if provided, receives task exceptions on the executing thread; the observer must synchronize its own shared state.

### Shutdown

The pool has the following shutdown operations:

- `drain()`: close admission and join all lanes. Returns false when called from one of its own worker threads. External owner must serialize lifecycle joins.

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
- Task exceptions are contained; the optional error observer receives them on the executing thread. Observer exceptions are contained as well.

## See also

- [Thread model](../concepts/thread_model.md)

## Related internal notes

- [ThreadPool internals](../internal/thread_pool_internals.md)
