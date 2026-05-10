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
#include <functional>
#include <optional>
#include <type_traits>
#include <utility>
#include <stop_token>
#include <thread>
#include <memory>
#include <vector>

#include "Workers/config.hpp"
#include "Workers/export.hpp"
#include "Workers/worker/affinity.hpp"
#include "Workers/queue/mpmc_queue.hpp"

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
    explicit WorkerHandle(std::size_t id) noexcept : id_(id) {}
    std::size_t id_{};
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
    return submit_task(Task{std::forward<F>(task), worker.index()});
  }

  /**
   * @brief Stop accepting new tasks and let already queued work drain.
   */
  void close() noexcept;

  /**
   * @brief Stop accepting new tasks and request all workers to stop promptly.
   */
  void request_stop() noexcept;


private:
  struct Task {
    struct FnBase {
      virtual ~FnBase() = default;
      virtual void call() = 0;
    };

    template <class F>
    struct FnModel final : FnBase {
      explicit FnModel(F&& fn) : fn_(std::forward<F>(fn)) {}
      void call() override { std::invoke(fn_); }
      F fn_;
    };

    std::unique_ptr<FnBase> fn;
    std::optional<std::size_t> preferred_worker;

    Task() = default;

    template <class F>
    Task(F&& f, std::optional<std::size_t> preferred)
      : fn(std::make_unique<FnModel<std::decay_t<F>>>(std::forward<F>(f))),
        preferred_worker(preferred) {}

    void operator()() {
      if (fn) fn->call();
    }

    explicit operator bool() const noexcept { return static_cast<bool>(fn); }
  };

  struct WorkerState {
    std::jthread thread;
    Queue::BlockingQueue<Task> q;
  };

  bool submit_task(Task t);

  WorkerState& worker(std::size_t i) noexcept { return *workers_[i]; }
  const WorkerState& worker(std::size_t i) const noexcept { return *workers_[i]; }

  void worker_main(std::size_t worker_id, std::stop_token st);

  ThreadPoolOptions opt_;
  std::vector<std::unique_ptr<WorkerState>> workers_;
  std::atomic<std::size_t> rr_{0};
  std::atomic<bool> accepting_{true};
};

} // namespace Workers::Worker
