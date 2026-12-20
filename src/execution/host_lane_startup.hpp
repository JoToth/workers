#pragma once
#include <Workers/execution/types.hpp>
#include <Workers/worker/thread_pool.hpp>
#include <future>
#include <chrono>

namespace Workers::execution::detail {
struct HostLaneStartup {
    // The future can become ready before ThreadPool::execute releases its
    // admission permit. Do not publish a spuriously saturated pool, even
    // with max_outstanding=1. No application work is admitted yet.
    static void await_permit_release(const Worker::ThreadPool& pool) {
        while (pool.outstanding_.load(std::memory_order_relaxed))
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
};
// The pool is private until this returns success. Strict routing ensures
// every lane initializes itself, not just an arbitrary available thread.
// A failed lane or final verification destroys and joins the unpublished pool.
template<class Initialize, class Verify>
Result<std::unique_ptr<Worker::ThreadPool>> start_host_lanes(
    Worker::ThreadPoolOptions options, Initialize initialize, Verify verify) {
    auto pool = std::make_unique<Worker::ThreadPool>(std::move(options));
    for (std::size_t i = 0; i < pool->worker_count(); ++i) {
        std::packaged_task<Status()> task([&initialize, i] { return initialize(i); });
        auto result = task.get_future();
        if (!pool->submit_to(*pool->try_get_worker(i), std::move(task)))
            return Status{ErrorCode::startup_failed, Phase::startup};
        auto status = result.get();
        HostLaneStartup::await_permit_release(*pool);
        if (!status) return status;
    }
    auto status = verify();
    if (!status) return status;
    return pool;
}
} // namespace Workers::execution::detail
