#pragma once

#include <Workers/process/process_pool.hpp>
#include <Workers/runtime/supervisor.hpp>

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace Workers::runtime {

// v0.7.0 Slice 14: a live logical Supervisor worker drives periodic
// ProcessPool::supervise_once() ticks. Does not transfer ownership or grant
// capabilities; DomainTree admission is a separate Slice 15 contract.
// Stop (and destruction) join the monitoring thread before returning. The
// Supervisor and ProcessPool must outlive the adapter.
// R05: each explicit start() session attempts at most eight replacements,
// including failed startups, across all slots. Wait at least 100 ms between
// automatic ticks, even when interval is smaller. Exhaustion stops automatic
// attempts; only explicit stop() followed by start() opens another session.
// R05b: automatically replace only observed crashes. A failed replacement
// delays the next automatic tick to at least 200 ms; no budget is replenished.
// Direct caller-driven ProcessPool::supervise_once() remains independent.
class ProcessPoolSupervisor final {
public:
    ProcessPoolSupervisor(Supervisor& supervisor, WorkerHandle worker,
                          process::ProcessPool& pool,
                          std::chrono::milliseconds interval = std::chrono::milliseconds{10}) noexcept;
    ProcessPoolSupervisor(const ProcessPoolSupervisor&) = delete;
    ProcessPoolSupervisor& operator=(const ProcessPoolSupervisor&) = delete;
    ~ProcessPoolSupervisor() noexcept;

    [[nodiscard]] process::Status start();
    [[nodiscard]] process::Status stop() noexcept;

private:
    Supervisor& supervisor_;
    WorkerHandle worker_;
    process::ProcessPool& pool_;
    std::chrono::milliseconds interval_;
    // The control mutex serializes start and stop; the scheduler uses a
    // different mutex for its interruptible interval wait, so joining
    // while holding control_mutex_ cannot deadlock the scheduler.
    std::mutex control_mutex_;
    std::mutex wait_mutex_;
    std::condition_variable_any wait_cv_;
    std::jthread monitor_;
};

} // namespace Workers::runtime
