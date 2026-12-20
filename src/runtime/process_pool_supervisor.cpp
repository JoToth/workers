#include <Workers/runtime/process_pool_supervisor.hpp>

#include <algorithm>

namespace Workers::runtime {

ProcessPoolSupervisor::ProcessPoolSupervisor(Supervisor& supervisor, WorkerHandle worker,
                                             process::ProcessPool& pool,
                                             std::chrono::milliseconds interval) noexcept
    : supervisor_(supervisor), worker_(worker), pool_(pool), interval_(interval) {}

ProcessPoolSupervisor::~ProcessPoolSupervisor() noexcept { (void)stop(); }

process::Status ProcessPoolSupervisor::start() {
    std::scoped_lock lock(control_mutex_);
    if (monitor_.joinable() || interval_ <= std::chrono::milliseconds::zero() ||
        !supervisor_.is_worker_live(worker_) || !pool_.slot_handle(0)) {
        return {process::ErrorCode::invalid_configuration,
                "process pool supervisor requires a live worker, active pool and positive interval"};
    }
    // A stoppable, interruptibly sleeping thread performs only explicit pool
    // ticks. Pool lifecycle locking, restart budgets, backoff and storm
    // fail-closed remain owned by ProcessPool (no duplicate policy state).
    monitor_ = std::jthread([this](std::stop_token stop_token) {
        // Per explicit monitoring session: finite attempts across all slots,
        // with a minimum interval even when the caller requests faster ticks.
        process::ProcessPool::AutomaticRestartSession session;
        const auto period = std::max(interval_, std::chrono::milliseconds{100});
        while (!stop_token.stop_requested() && session.remaining != 0) {
            std::unique_lock wait_lock(wait_mutex_);
            // Startup failures are attempt failures, not new child crashes.
            // Delay the next tick without replenishing the finite budget.
            const auto delay = session.startup_failed ? std::max(period, std::chrono::milliseconds{200}) : period;
            session.startup_failed = false;
            (void)wait_cv_.wait_for(wait_lock, stop_token, delay, [] { return false; });
            if (stop_token.stop_requested()) break;
            wait_lock.unlock();
            if (!supervisor_.is_worker_live(worker_)) break;
            (void)pool_.supervise_once_impl(&session);
        }
    });
    return {};
}

process::Status ProcessPoolSupervisor::stop() noexcept {
    std::scoped_lock lock(control_mutex_);
    if (monitor_.joinable()) {
        monitor_.request_stop();
        monitor_.join();
    }
    return {};
}

} // namespace Workers::runtime
