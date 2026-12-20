#pragma once

#include <syerror/SyError.hpp>
#include <Workers/timeout.hpp>
#include <Workers/cgroup.hpp>
#include <Workers/export.hpp>
#include <Workers/scheduling.hpp>
#include <vector>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <memory>
#include <string>
#include <utility>
#include <type_traits>

namespace Workers::execution {

class Runtime;
namespace detail {
struct DomainTag; struct ContextTag; struct WorkerTag; struct RequestTag;
}

// Invalid default value; only Runtime can mint a nonempty identity.
template<class Tag> class Id {
public:
    Id() = default;
    friend bool operator==(const Id&, const Id&) = default;
private:
    friend class Runtime;
    Id(std::uint64_t owner, std::uint64_t serial) : owner_(owner), serial_(serial) {}
    std::uint64_t owner_{};
    std::uint64_t serial_{};
};
using DomainId = Id<detail::DomainTag>;
using ContextId = Id<detail::ContextTag>;
using WorkerId = Id<detail::WorkerTag>;
using RequestId = Id<detail::RequestTag>;

enum class ErrorCode {
    ok, invalid_configuration, unsupported_feature, permission_denied, stale_handle,
    invalid_state, busy, would_deadlock, resource_exhausted, startup_failed,
    handshake_failed, policy_verification_failed, transport_error, protocol_error,
    task_failed, operation_not_found, deadline_exceeded, cancelled, boundary_lost,
    termination_failed, cleanup_pending, component_error, result_consumed, worker_unavailable
};
enum class Phase { none, configuration, provision, startup, cleanup };
struct Status {
    ErrorCode code{ErrorCode::ok};
    Phase phase{Phase::none};
    [[nodiscard]] explicit operator bool() const noexcept { return code == ErrorCode::ok; }
    [[nodiscard]] auto error() const;
};
namespace detail { struct CgroupAccess; struct CgroupState; }
struct CgroupCreateOptions;
struct AffinityReport;
template<class T> class Result;
// Copyable process-local reference. A default handle is unspecified; a failed
// acquisition or a removed handle is specified but invalid (never a fallback).
class WORKERS_API CgroupHandle {
public:
    CgroupHandle() = default;
    [[nodiscard]] bool specified() const noexcept { return specified_; }
    [[nodiscard]] explicit operator bool() const { return bool(status()); }
    [[nodiscard]] Status status() const;
    [[nodiscard]] Status remove() const;
    [[nodiscard]] Result<AffinityReport> affinity_report() const;
    [[nodiscard]] Result<std::vector<std::size_t>> requested_affinity() const;
    [[nodiscard]] Result<std::vector<std::size_t>> effective_affinity() const;
private:
    friend struct detail::CgroupAccess;
    friend CgroupHandle open_cgroup(CgroupOptions);
    friend CgroupHandle create_cgroup(CgroupCreateOptions);
    explicit CgroupHandle(Status failure) : acquisition_(failure), specified_(true) {}
    explicit CgroupHandle(std::shared_ptr<detail::CgroupState> state)
        : state_(std::move(state)), specified_(true) {}
    std::shared_ptr<detail::CgroupState> state_;
    Status acquisition_{};
    bool specified_{};
};
// Independently open an external domain; does not initialize Workers execution.
[[nodiscard]] WORKERS_API CgroupHandle open_cgroup(CgroupOptions options);
// Exactly one parent selector: an explicit delegated native directory or an
// owned branch handle. A branch enables its configured controllers for children
// and cannot itself accept workers. No external controller activation.
struct CgroupCreateOptions {
    std::string delegated_path;
    CgroupHandle parent;
    std::string name;
    std::optional<std::uint64_t> maximum_memory_bytes;
    std::optional<std::uint64_t> maximum_processes;
    std::optional<std::uint64_t> cpu_quota_us;
    std::uint64_t cpu_period_us{100000};
    bool allow_children{false};
    CgroupMode mode{CgroupMode::domain};
    std::vector<std::size_t> cpus;
    bool strict_affinity{false};
    std::shared_ptr<syerror::DelegateList> error_handlers;
};
[[nodiscard]] WORKERS_API CgroupHandle create_cgroup(CgroupCreateOptions options);
// A Status is the allocation-free result discriminant and typed details.
// A diagnostic materializes an owned SyError object only on demand.
using ExecutionError = syerror::ErrorObj<Status>;
inline auto Status::error() const {
    if (*this) return std::optional<ExecutionError>{};
    return std::optional<ExecutionError>{std::in_place, Status(*this)};
}
struct ErrorDispatchReport {
    std::size_t attempted{}; // Includes delegates whose predicate rejects the error.
    std::size_t failed{};    // Delegates that threw; the others were still attempted.
};

// C++20 value-or-error. A successful result always contains a value.
template<class T> class Result {
public:
    Result(T value) requires (!std::is_same_v<T, Status>) : value_(std::move(value)) {}
    static Result from_value(T value) { return Result(ValueTag{}, std::move(value)); }
    Result(Status status) : status_(status ? Status{ErrorCode::invalid_configuration} : status) {}
    [[nodiscard]] explicit operator bool() const noexcept { return value_.has_value(); }
    [[nodiscard]] Status status() const noexcept { return status_; }
    [[nodiscard]] auto error() const { return status_.error(); }
    // Checked access; callers can test the result before dereferencing.
    T& operator*() & { return value(); }
    const T& operator*() const & { return value(); }
    T&& operator*() && { return std::move(*this).value(); }
    T* operator->() { return std::addressof(value()); }
    const T* operator->() const { return std::addressof(value()); }
    T& value() & { return value_.value(); }
    const T& value() const & { return value_.value(); }
    T&& value() && { return std::move(value_.value()); }
private:
    struct ValueTag {};
    Result(ValueTag, T value) : value_(std::move(value)) {}
    std::optional<T> value_;
    Status status_{};
};

// Semantic names for public operation results; aliases preserve type identity.
using domain_result_t = Result<DomainId>;
using context_result_t = Result<ContextId>;
using worker_result_t = Result<WorkerId>;
using worker_selection_t = worker_result_t;
using timeout_result_t = Result<Workers::timeout>;

enum class State { created, starting, ready, draining, stopping, stopped, failed, cleanup_pending, restart_pending };
enum class Placement { host, child, process_group, custom };
enum class ThreadType { dedicated, pooled };
enum class TimeoutAction { keep_running, request_stop };
// provider_managed is explicit opt-in to a trusted application provider;
// it is NOT a security guarantee. required needs independent kernel evidence.
enum class IsolationRequirement { none, required, provider_managed };
enum class IsolationEvidence { none, provider_declared, cgroup_verified_at_start };
// Existing-only selection. Unspecified fields are unconstrained. Placement
// and lanes describe the admitted plan, not independent kernel evidence.
struct WorkerSelectionOptions {
    std::optional<DomainId> domain;
    std::optional<Placement> placement;
    std::optional<std::size_t> lanes;
    std::optional<ThreadType> thread_type;
    std::optional<IsolationRequirement> isolation;
    std::vector<std::size_t> affinity;
    bool require_scheduling{};
};
struct DomainSpec { std::string name; };
// Explicit opt-in to a context-scoped transport. This is a proposed message
// bound, not a negotiated or enforced wire capability in this stage.
struct TransportSpec { std::size_t max_message_bytes{64 * 1024}; };
struct TransportBinding { ContextId context; DomainId domain; std::uint64_t incarnation; };
struct PushOptions {
    std::optional<WorkerId> worker;
    std::optional<DomainId> domain;
    std::optional<Placement> placement;
    std::optional<std::size_t> lanes;
    std::optional<ThreadType> thread_type;
    std::optional<IsolationRequirement> isolation;
    std::optional<std::chrono::steady_clock::time_point> deadline;
    std::optional<std::chrono::steady_clock::duration> timeout;
    TimeoutAction timeout_action{TimeoutAction::keep_running};
    Priority priority{Priority::normal};
    std::optional<std::uint64_t> routing_key;
    bool strict_routing{true};
    std::vector<std::size_t> affinity;
};
struct ContextSpec {
    Placement placement{Placement::host};
    std::size_t lanes{1};
    std::size_t processes{1};
    std::string executable;
    // Explicit, caller-driven startup recovery only; zero disables it.
    std::size_t max_startup_retries{};
    IsolationRequirement isolation{IsolationRequirement::none};
    std::optional<TransportSpec> transport;
    ThreadType thread_type{ThreadType::pooled};
    std::size_t max_outstanding{64};
    TimeoutOptions timeout;
    std::vector<std::size_t> affinity;
    // Arguments for an ordinary process executable; no shell or task serialization.
    std::vector<std::string> arguments;
    CgroupHandle cgroup;
    bool strict_affinity{false};
};
// Startup observation, not a live kernel query. Member order is lane/child order.
struct AffinityWarning {
    ContextId context;
    std::size_t member_index{};
    std::vector<std::size_t> requested, effective, excluded;
    std::string cgroup_path; // nonempty for standalone cgroup diagnostics
};
using AffinityDiagnostic = syerror::ErrorObj<AffinityWarning>;
struct AffinityReport {
    std::vector<std::size_t> requested, effective;
    std::vector<std::vector<std::size_t>> members;
    std::vector<AffinityWarning> warnings;
};
struct WorkerSpec {
    std::string name;
    bool standalone_thread{};
    std::optional<WorkerId> owner_pool;
};
struct ThreadCounts { std::size_t owned{}, handled{}; };
struct WorkerPlan {
    DomainId domain;
    ContextSpec context;
    WorkerSpec worker;
    static WorkerPlan local(DomainId domain, std::size_t lanes = 1) {
        return {domain, {Placement::host, lanes, 1, {}}, {}};
    }
    static WorkerPlan process(DomainId domain, std::string executable, std::size_t lanes = 1) {
        return {domain, {Placement::child, lanes, 1, std::move(executable)}, {}};
    }
};
struct DomainSnapshot { DomainId id, parent; std::size_t depth{}; };
struct ContextSnapshot { ContextId id; DomainId domain; State state; std::uint64_t incarnation; Status last_status; ContextSpec spec; std::size_t startup_retries{}; IsolationEvidence isolation_evidence{IsolationEvidence::none}; bool transport_ready{}; std::optional<ThreadType> local_thread_type; bool scheduling_supported{}; };
struct WorkerSnapshot { WorkerId id; ContextId context; State state; };

// Snapshot queries return either the snapshot or a Status error.
using domain_snapshot_t = Result<DomainSnapshot>;
using context_snapshot_t = Result<ContextSnapshot>;
using worker_snapshot_t = Result<WorkerSnapshot>;

} // namespace Workers::execution
