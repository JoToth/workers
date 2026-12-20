#pragma once

#include <Workers/process/process_worker.hpp>
#include <memory>
#include <mutex>
#include <chrono>
#include <deque>
#include <cstdint>
#include <cstddef>
#include <optional>
#include <vector>

namespace Workers::runtime { class ProcessPoolMessageAdmission; class ProcessPoolSupervisor; }

namespace Workers::execution::detail { class ProcessGroupLease; }

namespace Workers::process {

// TDD Slices 01–04: validate configuration and independently owned child startup.
// Slice 05: explicit shutdown stops and reaps each owned child.
// Slice 06: a failed start rolls back all previously started slots.
// Slice 07: generations prevent stale handle reuse after shutdown/restart.
// Slice 08: observe unexpected child exit through the existing ProcessWorker exit record.
// Slice 09: one explicit tick replaces unexpectedly exited children.
// Slice 10: bounded rolling-window restart-budget enforced on replacement.
// Slice 11: optional capped exponential restart backoff.
// Slice 12: optional latched restart-storm protection after repeated crashes.
// Slice 13: lifecycle transitions serialize shutdown, start, supervision and queries.
// Optional rolling-window policy limits successful replacements during explicit
// supervision ticks. Absent policy preserves unlimited Slice 09 restarts.
struct RestartBudget {
    std::size_t max_restarts{0};
    std::chrono::milliseconds window{std::chrono::minutes{1}};
};

// A configured restart uses caller-driven supervision ticks for exponential
// waiting, capped at max_delay; no timer or watcher thread is introduced.
struct RestartBackoff {
    std::chrono::milliseconds initial_delay{std::chrono::milliseconds{100}};
    std::chrono::milliseconds max_delay{std::chrono::seconds{2}};
};

// Distinct from RestartBudget: count repeated crashes (not successful restarts)
// and latch the pool into fail-closed supervision (no timed auto-recovery).
// A latched pool never automatically recovers when its rolling window expires.
struct RestartStormGuard {
    std::size_t max_crashes{2};
    std::chrono::milliseconds window{std::chrono::seconds{2}};
};

class ProcessPool final {
public:
    // Opaque-in-use lifetime token. A slot index alone is NOT a safe handle:
    // the same slot can be reused after shutdown and start.
    struct SlotHandle {
        std::size_t slot_index{};
        std::uint64_t generation{};
    };

    explicit ProcessPool(std::vector<ProcessSpec> slots);
    ProcessPool(std::vector<ProcessSpec> slots, RestartBudget budget);
    ProcessPool(std::vector<ProcessSpec> slots, RestartBackoff backoff);
    ProcessPool(std::vector<ProcessSpec> slots, RestartStormGuard storm_guard);

    [[nodiscard]] Status start();
    [[nodiscard]] Status shutdown();
    [[nodiscard]] std::optional<SlotHandle> slot_handle(std::size_t slot_index) const noexcept;
    [[nodiscard]] bool is_current(SlotHandle handle) const noexcept;
    // Report the observed exit of an active slot; invalidated handles and
    // intentional pool shutdown never expose child exit records.
    [[nodiscard]] std::optional<ProcessExit> unexpected_exit(SlotHandle handle) const noexcept;
    // Current slot only; nullopt for stale handles, none until a cause is known.
    [[nodiscard]] std::optional<RestartCause> restart_cause(SlotHandle handle) const noexcept;
    // One supervision tick should replace eligible unexpectedly exited children.
    // Scheduling ticks is a later Supervisor integration concern (Slice 14).
    [[nodiscard]] Status supervise_once();

private:
    friend class Workers::execution::detail::ProcessGroupLease;
    [[nodiscard]] Status start_impl(const std::function<void()>* body, detail::BodyCgroup* cgroup = nullptr);
    friend class Workers::runtime::ProcessPoolMessageAdmission;
    friend class Workers::runtime::ProcessPoolSupervisor;
    struct AutomaticRestartSession {
        std::size_t remaining{8};
        std::size_t next_slot{0};
        bool startup_failed{false};
    };
    [[nodiscard]] Status supervise_once_impl(AutomaticRestartSession* automatic);
    // Guards the entire lifecycle and its child ownership/handle state. A
    // supervision tick and shutdown can never mutate workers_ concurrently.
    // Recursive only for same-thread callback queries and nested requests.
    // The depth is protected by this gate; mutation from a callback is refused.
    mutable std::recursive_mutex lifecycle_mutex_;
    std::size_t dispatch_depth_{0};
    bool active_{false};
    // Optional preallocated exit records are used only by the internal body group.
    [[nodiscard]] Status shutdown_locked(std::vector<std::optional<ProcessExit>>* exits = nullptr); // mutex held; used by rollback
    [[nodiscard]] bool is_current_locked(SlotHandle handle) const noexcept;
    std::vector<ProcessSpec> slots_;
    std::vector<std::unique_ptr<ProcessWorker>> workers_;
    // Retained across shutdown(): restarting this pool never reuses the
    // generation of its previous active slot lifetime.
    std::uint64_t generation_{0};
    // A replacement invalidates only its own slot handle, not healthy slots.
    std::vector<std::uint64_t> slot_generations_;
    std::optional<RestartBudget> restart_budget_;
    std::optional<RestartBackoff> restart_backoff_;
    std::optional<RestartStormGuard> restart_storm_guard_;
    // Crash timestamps are distinct from successful restart-budget timestamps.
    // Record a slot generation only once even if supervision observes the same
    // dead child repeatedly (for example during future retry/backoff policies).
    std::deque<std::chrono::steady_clock::time_point> crash_events_;
    std::vector<std::uint64_t> observed_crash_generations_;
    bool storm_latched_{false};
    struct BackoffSlot {
        std::chrono::milliseconds next_delay{};
        std::optional<std::chrono::steady_clock::time_point> due_at;
    };
    // Per-slot retry deadlines prevent healthy slots from sharing a crash timer.
    std::vector<BackoffSlot> backoff_slots_;
    // Successful replacement timestamps, in time order; unsuccessful attempts
    // do not consume the budget. A shutdown does not defeat a rolling window.
    std::deque<std::chrono::steady_clock::time_point> successful_restarts_;
};

} // namespace Workers::process
