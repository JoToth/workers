/* BSD 3-Clause License
*
* Copyright (c) 2026, Jozsef Toth
* All rights reserved.
*
* Redistribution and use in source and binary forms, with or without
* modification, are permitted provided that the following conditions are met:
*
* 1. Redistributions of source code must retain the above copyright notice,
*    this list of conditions and the following disclaimer.
*
* 2. Redistributions in binary form must reproduce the above copyright notice,
*    this list of conditions and the following disclaimer in the documentation
*    and/or other materials provided with the distribution.
*
* 3. Neither the name of the copyright holder nor the names of its
*    contributors may be used to endorse or promote products derived from
*    this software without specific prior written permission.
*
* THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
* AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
* IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
* ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE
* LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
* CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
* SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
* INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
* CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
* ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
* POSSIBILITY OF SUCH DAMAGE.
*/

#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <optional>
#include <type_traits>
#include <utility>
#include <stop_token>
#include <thread>
#include <memory>
#include <vector>

#include "Workers/config.hpp"
#include "Workers/scheduling.hpp"
#include "Workers/export.hpp"
#include "Workers/worker/affinity.hpp"
#include "Workers/queue/mpmc_queue.hpp"

namespace Workers::execution::detail { struct HostLaneStartup; }

namespace Workers::Worker {

/**
 * @brief Configuration options for ThreadPool.
 */
struct ThreadPoolOptions {
  /**
   * @brief Pin worker threads to CPUs (best-effort).
   */
  bool pin_threads = false;

  /**
   * @brief Prefer cache-local execution (per-worker queues first).
   */
  bool prefer_cache_local = true;

  /**
   * @brief Enable a lightweight best-effort work stealing slow path.
   *
   * When enabled, an idle worker may attempt to steal a single task from
   * other workers' queues.
   */
  bool enable_steal = true;

  // Zero preserves automatic thread count / unbounded admission.
  std::size_t thread_count = 0;
  std::size_t max_outstanding = 0;
  // Observer runs on the executing thread; observer exceptions are contained.
  std::function<void(std::exception_ptr)> on_task_error;
  // Explicit, required CPU pinning (Linux). Lane i uses affinity[i % size()].
  // Empty preserves the original best-effort pin_threads behavior.
  std::vector<std::size_t> affinity;
  // Restrict stealing to explicitly preferred targets; preserve FIFO lane
  // dispatch for untargeted work when used by the unified API.
  bool steal_preferred_only = false;
};

/**
 * @brief Returns the current running worker-context id for this thread, if any.
 *
 * This is a runtime observer over thread-local execution context. It is not
 * tied to a specific ThreadPool instance.
 */
WORKERS_API std::optional<std::size_t> current_worker_id() noexcept;

/**
 * @brief Fixed-size worker thread pool.
 *
 * Creates `logical_cpu_count() * THREADS_PER_CPU_CORE` worker threads (minimum 1).
 *
 * - submit(): round-robin distribution
 * - submit_to(): sticky scheduling (cache locality)
 * - close(): stop accepting new tasks and drain queued work
 * - request_stop(): stop accepting new tasks and request workers to stop
 */
class WORKERS_API ThreadPool {
public:
  /**
   * @brief Opaque handle identifying a worker in this pool.
   *
   * Handles are obtained from try_get_worker() and are valid only for the
   * lifetime of the owning ThreadPool instance.
   */
  class WorkerHandle {
    friend class ThreadPool;

  public:
    WorkerHandle(const WorkerHandle&) = default;
    WorkerHandle& operator=(const WorkerHandle&) = default;

    /**
     * @brief Returns the stable worker id represented by this handle.
     *
     * Useful for sticky routing, diagnostics, and log correlation.
     */
    [[nodiscard]] std::size_t id() const noexcept { return id_; }

    /**
     * @brief Returns the stable index represented by this handle.
     *
     * Alias for id().
     */
    [[nodiscard]] std::size_t index() const noexcept { return id(); }

  private:
    explicit WorkerHandle(std::size_t id, std::uint64_t owner) noexcept : id_(id), owner_(owner) {}
    std::size_t id_{};
    std::uint64_t owner_{};
  };

  struct PushOptions {
    std::optional<WorkerHandle> worker;
    bool strict = true;
    Priority priority{Priority::normal};
    std::optional<std::uint64_t> routing_key;
  };

  /**
   * @brief Construct a thread pool and start worker threads.
   */
  explicit ThreadPool(ThreadPoolOptions options = {});

  /**
   * @brief Destructor. Requests stop, wakes workers, and waits for them to exit.
   */
  ~ThreadPool();

  ThreadPool(const ThreadPool&) = delete;
  ThreadPool& operator=(const ThreadPool&) = delete;

  /**
   * @brief Number of worker threads.
   */
  std::size_t worker_count() const noexcept { return workers_.size(); }

  /**
   * @brief True while the pool still accepts new tasks.
   */
  [[nodiscard]] bool accepting() const noexcept {
    return accepting_.load(std::memory_order_acquire);
  }

  /**
   * @brief Returns a validated handle for a worker index.
   */
  [[nodiscard]] std::optional<WorkerHandle> try_get_worker(std::size_t worker_id) const noexcept;

  /**
   * @brief Submit a task using round-robin distribution.
   *
   * Accepts any callable invocable as `void()`, including move-only callables.
   *
   * @return true if the task was accepted; false if the pool is no longer accepting work.
   */
  template <class F>
    requires std::invocable<std::decay_t<F>&> && std::is_constructible_v<std::decay_t<F>, F>
  [[nodiscard]] bool submit(F&& task) {
    return submit_task(Task{std::forward<F>(task), std::nullopt});
  }

  /**
   * @brief Submit a task to a specific worker (sticky scheduling).
   *
   * Accepts any callable invocable as `void()`, including move-only callables.
   *
   * @return true if the task was accepted; false if the pool is no longer accepting work.
   */
  template <class F>
    requires std::invocable<std::decay_t<F>&> && std::is_constructible_v<std::decay_t<F>, F>
  [[nodiscard]] bool submit_to(WorkerHandle worker, F&& task) {
    if (worker.owner_ != owner_) return false;
    return submit_task(Task{std::forward<F>(task), worker.index(), true});
  }

  // Options-first aliases. A strict target cannot be stolen; a preferred
  // target may be stolen. A false result means no task was admitted.
  template <class F>
    requires std::invocable<std::decay_t<F>&> && std::is_constructible_v<std::decay_t<F>, F>
  [[nodiscard]] bool push(F&& task) { return submit(std::forward<F>(task)); }

  template <class F>
    requires std::invocable<std::decay_t<F>&> && std::is_constructible_v<std::decay_t<F>, F>
  [[nodiscard]] bool push(const PushOptions& options, F&& task) {
    if (options.worker && (options.worker->owner_ != owner_ || options.routing_key)) return false;
    if (!Workers::detail::valid_priority(options.priority)) return false;
    std::optional<std::size_t> target;
    if (options.worker) target = options.worker->index();
    else if (options.routing_key) target = *options.routing_key % worker_count();
    return submit_task(Task{std::forward<F>(task), target,
        target.has_value() && options.strict, options.priority});
  }

  // External lifecycle owner only: close admission and join all lanes.
  // Returns false if invoked from a lane of this pool. Lifecycle join calls
  // must be serialized by the owner; request_stop may abandon queued work.
  bool drain();
  [[nodiscard]] bool on_worker_thread() const noexcept;

  /**
   * @brief Stop accepting new tasks and let already queued work drain.
   */
  void close() noexcept;

  /**
   * @brief Stop accepting new tasks and request all workers to stop promptly.
   */
  void request_stop() noexcept;


private:
  friend struct Workers::execution::detail::HostLaneStartup;
  struct Task {
    struct FnBase {
      virtual ~FnBase() = default;
      virtual void call() = 0;
    };

    template <class F>
    struct FnModel final : FnBase {
      template<class U> explicit FnModel(U&& fn) : fn_(std::forward<U>(fn)) {}
      void call() override { std::invoke(fn_); }
      F fn_;
    };

    struct ReleasePermit {
      void operator()(std::atomic<std::size_t>* counter) const noexcept {
        counter->fetch_sub(1, std::memory_order_relaxed);
      }
    };
    std::unique_ptr<std::atomic<std::size_t>, ReleasePermit> permit;
    std::unique_ptr<FnBase> fn;
    std::optional<std::size_t> preferred_worker;
    bool strict{};
    Priority priority{Priority::normal};

    Task() = default;

    template <class F>
    Task(F&& f, std::optional<std::size_t> preferred, bool fixed = false,
         Priority level = Priority::normal)
      : fn(std::make_unique<FnModel<std::decay_t<F>>>(std::forward<F>(f))),
        preferred_worker(preferred), strict(fixed), priority(level) {}

    void operator()() {
      if (fn) fn->call();
    }

    explicit operator bool() const noexcept { return static_cast<bool>(fn); }
  };

  struct WorkerState {
    // Queue must outlive its own thread even if WorkerState is destroyed
    // independently (members are destroyed in reverse declaration order).
    Queue::BlockingQueue<Task> q;
    std::jthread thread;
  };

  bool submit_task(Task t);

  WorkerState& worker(std::size_t i) noexcept { return *workers_[i]; }
  const WorkerState& worker(std::size_t i) const noexcept { return *workers_[i]; }

  void worker_main(std::size_t worker_id, std::stop_token st);
  void execute(Task& task) noexcept;

  ThreadPoolOptions opt_;
  const std::uint64_t owner_;
  // Must outlive all queued tasks, including abandoned tasks.
  std::atomic<std::size_t> outstanding_{0};
  std::vector<std::unique_ptr<WorkerState>> workers_;
  std::atomic<std::size_t> rr_{0};
  std::atomic<bool> accepting_{true};
};

} // namespace Workers::Worker
