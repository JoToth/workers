#include "../runtime/callback_reservation.hpp"
#include <Workers/process/process_pool.hpp>
#include "body_cgroup.hpp"

#include <algorithm>
#include <utility>

namespace Workers::process {

ProcessPool::ProcessPool(std::vector<ProcessSpec> slots)
    : slots_(std::move(slots)), slot_generations_(slots_.size(), 0),
      observed_crash_generations_(slots_.size(), 0) {}

// Slice 10: optional rolling-window budget; the default constructor remains unlimited.
ProcessPool::ProcessPool(std::vector<ProcessSpec> slots, RestartBudget budget)
    : ProcessPool(std::move(slots)) {
    restart_budget_ = budget;
}

// Slice 11: optional bounded backoff applied only during explicit supervision.
ProcessPool::ProcessPool(std::vector<ProcessSpec> slots, RestartBackoff backoff)
    : ProcessPool(std::move(slots)) {
    restart_backoff_ = backoff;
}

// Slice 12: store a crash-counting policy with a latched fail-closed state.
ProcessPool::ProcessPool(std::vector<ProcessSpec> slots, RestartStormGuard guard)
    : ProcessPool(std::move(slots)) {
    restart_storm_guard_ = guard;
}

Status ProcessPool::start() { return start_impl(nullptr); }

Status ProcessPool::start_impl(const std::function<void()>* body, detail::BodyCgroup* cgroup) {
    std::scoped_lock guard(lifecycle_mutex_);
    if (slots_.empty()) {
        return {ErrorCode::invalid_configuration, "process pool requires at least one slot"};
    }
    if (active_) {
        return {ErrorCode::invalid_configuration, "process pool already started"};
    }

    if (!workers_.empty()) {
        return {ErrorCode::invalid_configuration, "process pool cleanup must finish before restart"};
    }

    // Each slot owns a distinct child. ProcessWorker reports the actual
    // posix_spawn/READY failure (including a nonexistent executable).
    for (const auto& spec : slots_) {
        auto worker = std::make_unique<ProcessWorker>(spec);
        // Keep each candidate in the pool while startup is serialized.
        workers_.push_back(std::move(worker));
        const auto status = body ? workers_.back()->start_body(*body, cgroup) : workers_.back()->start();
        if (!status) {
            if (cgroup) cgroup->cancel();
            // Roll back every earlier slot and the failed candidate.
            // shutdown_locked() retains any unresolved child for retry;
            // calling the public locking shutdown() here would deadlock.
            (void)shutdown_locked();
            return status;
        }
    }
    if (cgroup) {
        auto status = cgroup->release();
        if (!status) { cgroup->cancel(); (void)shutdown_locked(); return status; }
    }
    // Only a fully successful start establishes a new active lifetime.
    // A shutdown does not reset this counter (prevents slot-index ABA).
    ++generation_;
    for (std::size_t index = 0; index < workers_.size(); ++index) {
        slot_generations_[index] = generation_;
    }
    active_ = true;
    if (restart_backoff_) {
        // A new explicit pool lifetime starts at the initial delay.
        const auto cap = std::max(restart_backoff_->max_delay, std::chrono::milliseconds::zero());
        const auto initial = std::clamp(restart_backoff_->initial_delay,
                                        std::chrono::milliseconds::zero(), cap);
        backoff_slots_.assign(slots_.size(), BackoffSlot{initial, std::nullopt});
    }
    return {};
}

// Shut down every owned worker even when another worker fails. Retain the
// first error and any still-owned child for an explicit later cleanup retry.
Status ProcessPool::shutdown() {
    std::unique_lock guard(lifecycle_mutex_);
    if (!Workers::detail::CallbackReservation::drain(guard, dispatch_depth_)) return {ErrorCode::invalid_configuration, "shutdown from pool callback"};
    return shutdown_locked();
}

Status ProcessPool::shutdown_locked(std::vector<std::optional<ProcessExit>>* exits) {
    active_ = false;
    Status first_error;
    bool cleanup_pending = false;
    for (std::size_t i = 0; i < workers_.size(); ++i) {
        auto& worker = workers_[i];
        Status result = worker->shutdown();
        if (exits) {
            if (auto observed = worker->exit()) (*exits)[i] = observed;
        }
        if (!result && first_error) {
            first_error = std::move(result);
        }
        // shutdown() has joined its receiver and drained writers. Inspect
        // ownership, not the status category (a timeout may still reap).
        std::scoped_lock child_lock(worker->mutex_);
        cleanup_pending = cleanup_pending || worker->pid_ > 0;
    }
    if (!cleanup_pending) workers_.clear();
    return std::move(first_error);
}


// A handle denotes the slot's current child lifetime, not just its index.
std::optional<ProcessPool::SlotHandle> ProcessPool::slot_handle(std::size_t slot_index) const noexcept {
    std::scoped_lock guard(lifecycle_mutex_);
    if (!active_ || slot_index >= workers_.size()) return std::nullopt;
    return SlotHandle{slot_index, slot_generations_[slot_index]};
}

bool ProcessPool::is_current(SlotHandle handle) const noexcept {
    std::scoped_lock guard(lifecycle_mutex_);
    return is_current_locked(handle);
}

bool ProcessPool::is_current_locked(SlotHandle handle) const noexcept {
    return active_ && handle.slot_index < workers_.size() &&
           handle.generation == slot_generations_[handle.slot_index];
}

// A current handle denotes a child owned by the pool, so its observed exit
// is unexpected until the caller explicitly shuts down (and releases) that
// child. ProcessWorker::exit() performs the nonblocking OS wait/reap and
// preserves the real signal or exit code; no extra monitor or retry loop.
std::optional<ProcessExit> ProcessPool::unexpected_exit(SlotHandle handle) const noexcept {
    std::scoped_lock guard(lifecycle_mutex_);
    if (!is_current_locked(handle)) return std::nullopt;
    return workers_[handle.slot_index]->exit();
}

std::optional<RestartCause> ProcessPool::restart_cause(SlotHandle handle) const noexcept {
    std::scoped_lock guard(lifecycle_mutex_);
    if (!is_current_locked(handle)) return std::nullopt;
    return workers_[handle.slot_index]->restart_cause();
}

// One explicit supervision tick, scheduled optionally by ProcessPoolSupervisor.
// Never replace a live slot; its ProcessWorker exit record is the evidence
// of an unexpected exit. A replacement child is started from the saved spec.
Status ProcessPool::supervise_once() {
    return supervise_once_impl(nullptr);
}

Status ProcessPool::supervise_once_impl(AutomaticRestartSession* automatic) {
    std::unique_lock guard(lifecycle_mutex_);
    if (!Workers::detail::CallbackReservation::drain(guard, dispatch_depth_)) return {ErrorCode::invalid_configuration, "supervision from pool callback"};
    if (!active_) {
        return {ErrorCode::invalid_configuration, "process pool is stopped"};
    }
    // Once tripped, expiration of the rolling window cannot reopen supervision.
    if (storm_latched_) {
        return {ErrorCode::resource_limit, "process pool restart storm latched"};
    }
    for (std::size_t offset = 0; offset < workers_.size(); ++offset) {
        const auto index = automatic ? (automatic->next_slot + offset) % workers_.size() : offset;
        if (!workers_[index]->exit().has_value()) continue;
        const auto cause = workers_[index]->restart_cause();
        // Automatic recovery is restricted to observed unexpected crashes.
        // Explicit manual replacement remains available for terminal slots.
        if (automatic && cause != RestartCause::crash) continue;
        if (cause == RestartCause::crash && restart_storm_guard_ &&
            observed_crash_generations_[index] != slot_generations_[index]) {
            // Count *crashes*, never successful replacement attempts. A single
            // crashed child cannot consume multiple credits across early ticks.
            observed_crash_generations_[index] = slot_generations_[index];
            const auto now = std::chrono::steady_clock::now();
            while (!crash_events_.empty() &&
                   now - crash_events_.front() >= restart_storm_guard_->window) {
                crash_events_.pop_front();
            }
            crash_events_.push_back(now);
            if (crash_events_.size() >= restart_storm_guard_->max_crashes) {
                storm_latched_ = true;
                return {ErrorCode::resource_limit, "process pool restart storm latched"};
            }
        }
        if (restart_backoff_) {
            // Schedule once per crash: repeated early ticks do not move the deadline.
            auto& retry = backoff_slots_[index];
            const auto now = std::chrono::steady_clock::now();
            if (!retry.due_at) {
                retry.due_at = now + retry.next_delay;
                continue;
            }
            if (now < *retry.due_at) continue; // Do not spawn before the deadline.
        }
        if (restart_budget_) {
            // Oldest successful replacements expire from the rolling window.
            const auto now = std::chrono::steady_clock::now();
            while (!successful_restarts_.empty() &&
                   now - successful_restarts_.front() >= restart_budget_->window) {
                successful_restarts_.pop_front();
            }
            if (successful_restarts_.size() >= restart_budget_->max_restarts) {
                return {ErrorCode::resource_limit, "process pool restart budget exhausted"};
            }
        }
        // Automatic scheduling permits only one attempt per tick and charges
        // even failed spawn/READY attempts. Manual ticks retain their contract.
        if (automatic) {
            --automatic->remaining;
            automatic->next_slot = (index + 1) % workers_.size();
        }
        auto replacement = std::make_unique<ProcessWorker>(slots_[index]);
        const auto status = replacement->start();
        if (!status) {
            if (automatic) automatic->startup_failed = true;
            // Failed startup has resolved the candidate's ownership before
            // returning. Leave existing slots and the restart budget intact.
            return status;
        }
        if (restart_budget_) {
            successful_restarts_.push_back(std::chrono::steady_clock::now());
        }
        if (restart_backoff_) {
            auto& retry = backoff_slots_[index];
            retry.due_at.reset();
            // Saturating doubling avoids overflow and never exceeds max_delay.
            const auto cap = std::max(restart_backoff_->max_delay, std::chrono::milliseconds::zero());
            retry.next_delay += std::min(retry.next_delay, cap - retry.next_delay);
        }
        workers_[index] = std::move(replacement);
        slot_generations_[index] = ++generation_; // Invalidate only the replaced slot.
        if (automatic) return {};
    }
    return {};
}

} // namespace Workers::process
