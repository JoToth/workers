#pragma once
#include <Workers/execution/types.hpp>
#include <memory>
#include <future>
#include <span>
#include <type_traits>

namespace Workers::execution {

enum class Selection { Default, Disabled, Owned, Borrowed };

// Move-only selection. Borrowed objects must outlive successful Runtime close.
template<class T> class ComponentSelection {
public:
    ComponentSelection() = default;
    ComponentSelection(ComponentSelection&& other) noexcept
        : mode_(std::exchange(other.mode_, Selection::Disabled)), owned_(std::move(other.owned_)), borrowed_(std::exchange(other.borrowed_, nullptr)) {}
    ComponentSelection& operator=(ComponentSelection&& other) noexcept {
        if (this != &other) {
            mode_ = std::exchange(other.mode_, Selection::Disabled);
            owned_ = std::move(other.owned_);
            borrowed_ = std::exchange(other.borrowed_, nullptr);
        }
        return *this;
    }
    template<class U> requires std::is_convertible_v<U*, T*>
    ComponentSelection(ComponentSelection<U>&& other) noexcept
        : mode_(std::exchange(other.mode_, Selection::Disabled)), owned_(std::move(other.owned_)), borrowed_(std::exchange(other.borrowed_, nullptr)) {}
    static ComponentSelection disabled() { ComponentSelection s; s.mode_ = Selection::Disabled; return s; }
    static ComponentSelection owned(std::unique_ptr<T> value) { ComponentSelection s; s.mode_ = Selection::Owned; s.owned_ = std::move(value); return s; }
    static ComponentSelection borrowed(T& value) { ComponentSelection s; s.mode_ = Selection::Borrowed; s.borrowed_ = &value; return s; }
    [[nodiscard]] Selection mode() const noexcept { return mode_; }
    [[nodiscard]] T* get() const noexcept { return mode_ == Selection::Owned ? owned_.get() : borrowed_; }
private:
    template<class> friend class ComponentSelection;
    Selection mode_{Selection::Default};
    std::unique_ptr<T> owned_;
    T* borrowed_{};
};
template<class T> auto own(std::unique_ptr<T> value) { return ComponentSelection<T>::owned(std::move(value)); }
template<class T> auto borrow(T& value) { return ComponentSelection<T>::borrowed(value); }

// Synchronous lifecycle contract only. No dispatch or kernel evidence yet.
// A provisioned lease is stopped, uniquely owned and scoped to one context.
// A failed/throwing provision must leave no live resources outside a returned lease.
// stop success certifies all resources and callbacks are retired; failure retains ownership.
class ExecutionLease {
public:
    virtual ~ExecutionLease() noexcept = default;
    virtual Status start() = 0;
    virtual Status stop() = 0;
};
using lease_provision_t = Result<std::unique_ptr<ExecutionLease>>;

// Optional local callable capability. The implementation is trusted: start
// must establish the declared thread mode; enqueue takes unique task ownership.
// A failed/throwing enqueue must not execute or retain the task; successful
// enqueue must execute it at most once or retire it without execution on stop.
// stop success retires every accepted task and all callbacks. Calls are made
// outside the Runtime record mutex; a task may begin before enqueue returns.
class LocalExecutionLease : public ExecutionLease {
public:
    virtual ThreadType thread_type() const noexcept = 0;
    virtual Status enqueue(std::packaged_task<void()> task) = 0;
    // Optional capabilities. A trusted custom backend must establish and
    // verify its declared CPU mapping before start succeeds. No kernel
    // isolation claim follows from this declaration.
    virtual std::span<const std::size_t> affinity() const noexcept { return {}; }
    virtual bool supports_scheduling() const noexcept { return false; }
    virtual Status enqueue_with_options(const SchedulingOptions&, std::packaged_task<void()>) {
        return {ErrorCode::unsupported_feature};
    }
};


// Owns policy resources only, never the execution lease or child lifecycle.
// verify reports the trusted provider's declaration, not independent proof.
// release success retires all owned resources; failure retains ownership and
// must permit a later release retry. Called only after execution retirement.
class IsolationLease {
public:
    virtual ~IsolationLease() noexcept = default;
    virtual Status verify(const ExecutionLease&) = 0;
    virtual Status release() = 0;
};
using isolation_provision_t = Result<std::unique_ptr<IsolationLease>>;
// prepare validates and provisions policy resources for one context. A failure
// or exception must leave no live resources outside a returned lease. Calls
// may overlap across contexts. No Runtime record mutex is held.
class IsolationProvider {
public:
    virtual ~IsolationProvider() noexcept = default;
    virtual isolation_provision_t prepare(const ContextSpec&) = 0;
};

// validate/provision may run concurrently for different contexts, including
// calls on the same factory. Implementations must synchronize shared state.
class ExecutionFactory {
public:
    virtual ~ExecutionFactory() noexcept = default;
    virtual Status validate(const ContextSpec&) = 0;
    virtual lease_provision_t provision(const ContextSpec&) = 0;
    // Explicit policy-aware provisioning. The policy lease is valid until
    // execution retirement. Legacy factories never silently ignore policy.
    virtual lease_provision_t provision_with_policy(const ContextSpec&, const IsolationLease&) {
        return Status{ErrorCode::unsupported_feature, Phase::provision};
    }
};

// A context-scoped communication session. Start success is only the trusted
// component's readiness declaration, not authentication or delivery evidence.
// close success retires all session resources/callbacks; failure retains
// ownership and permits a retry. The execution lease remains alive until
// close succeeds. No message exchange contract is implemented in this stage.
class Transport {
public:
    virtual ~Transport() noexcept = default;
    virtual Status start() = 0;
    virtual Status close() = 0;
};
using transport_provision_t = Result<std::unique_ptr<Transport>>;
// Validate before execution provisioning. Provision after execution start and
// provider verification, for the current incarnation only. Failed/throwing
// provision must not leave live resources outside a returned session. Binding
// and spec references are call-scoped; the execution lease is valid until
// successful session close. Calls can overlap across distinct contexts.
class TransportFactory {
public:
    virtual ~TransportFactory() noexcept = default;
    virtual Status validate(const TransportSpec&) = 0;
    virtual transport_provision_t provision(const TransportBinding&, const TransportSpec&, const ExecutionLease&) = 0;
};

// Immutable selection snapshot. Lanes and placement are planned values, not
// kernel evidence. The view is valid only for the duration of select().
struct WorkerCandidate {
    WorkerId worker;
    ContextId context;
    DomainId domain;
    std::uint64_t incarnation;
    Placement placement;
    std::size_t lanes;
};
// Existing-worker selection only; no admission, dispatch or resource ownership.
// Calls may overlap. Implementations synchronize their own mutable state and
// must not recursively invoke selection on the same Runtime. Read-only
// snapshots and independent context operations are allowed. A returned worker
// must be in the supplied candidates; Runtime revalidates it before returning.
class Scheduler {
public:
    virtual ~Scheduler() noexcept = default;
    virtual worker_selection_t select(std::span<const WorkerCandidate>) = 0;
};

// A confirmed startup failure after successful lease cleanup, not a crash event.
struct StartupFailure {
    ContextId context;
    DomainId domain;
    std::uint64_t incarnation;
    Status status;
    std::size_t attempts, limit;
};
enum class RecoveryDecision { decline, retry };
using recovery_decision_t = Result<RecoveryDecision>;
// Decisions are advisory. Runtime enforces eligibility and budget. Callbacks
// may overlap across contexts and must synchronize shared state. The event
// reference is valid only during the call. No Runtime mutex is held.
class SupervisorPolicy {
public:
    virtual ~SupervisorPolicy() noexcept = default;
    virtual recovery_decision_t decide(const StartupFailure&) = 0;
};

} // namespace Workers::execution
