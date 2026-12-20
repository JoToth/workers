#include <Workers/execution/runtime.hpp>
#include "identity_sequence.hpp"
#include "host_backend.hpp"
#include "cgroup_access.hpp"
#if WORKERS_ENABLE_PROCESS_RUNTIME
#include "process_backend.hpp"
#endif
#include "deadline_service.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <limits>
#include <map>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

namespace Workers::execution {
namespace {
using EC = ErrorCode;
constexpr Status error(EC code, Phase phase = Phase::none) { return {code, phase}; }
detail::IdentitySequence next_owner{1};
thread_local const void* executing_runtime = nullptr;
struct ExecutingScope {
    const void* previous;
    explicit ExecutingScope(const void* owner) : previous(std::exchange(executing_runtime, owner)) {}
    ~ExecutingScope() { executing_runtime = previous; }
};
using Counter = std::atomic<std::size_t>;
struct AdmissionPermit {
    std::shared_ptr<Counter> context, worker;
    AdmissionPermit(std::shared_ptr<Counter> c, std::shared_ptr<Counter> w)
        : context(std::move(c)), worker(std::move(w)) {
        context->fetch_add(1); worker->fetch_add(1);
    }
    ~AdmissionPermit() { worker->fetch_sub(1); context->fetch_sub(1); }
};
// A short atomic admission gate: -1 is an exclusive graph/close claim;
// nonnegative values count active context operations. No mutex is held
// across backend calls and callbacks may attempt (but not wait on) claims.
struct Claim {
    std::atomic<int>& gate;
    bool shared;
    bool acquired{};
    explicit Claim(std::atomic<int>& g, bool concurrent = false) : gate(g), shared(concurrent) {
        if (!shared) {
            int expected = 0;
            acquired = gate.compare_exchange_strong(expected, -1);
        } else {
            auto count = gate.load();
            while (count >= 0 && count < std::numeric_limits<int>::max()) {
                if (gate.compare_exchange_weak(count, count + 1)) { acquired = true; break; }
            }
        }
    }
    ~Claim() {
        if (acquired) {
            if (shared) gate.fetch_sub(1);
            else gate.store(0);
        }
    }
};
struct ContextClaim {
    std::mutex& mutex;
    bool& active;
    bool acquired;
    ContextClaim(std::mutex& m, bool& a) : mutex(m), active(a) {
        std::lock_guard lock(mutex);
        acquired = !active;
        if (acquired) active = true;
    }
    ~ContextClaim() {
        if (acquired) { std::lock_guard lock(mutex); active = false; }
    }
};
bool removable(State state) { return state == State::stopped || state == State::failed || state == State::created; }
}

struct Runtime::Impl {
    struct Domain { DomainSnapshot view; DomainSpec spec; };
    struct Context { ContextSnapshot view; std::unique_ptr<ExecutionLease> lease; bool private_context{}; bool active{}; bool startup_retryable{}; std::unique_ptr<IsolationLease> policy; std::unique_ptr<Transport> transport; std::shared_ptr<Counter> outstanding = std::make_shared<Counter>(0);
        std::function<void(std::stop_token)> body;
        std::shared_ptr<detail::CgroupUse> cgroup_use;
        std::optional<Status> body_completion;
        std::optional<detail::AffinityMembers> affinity_members;
        std::optional<ContextId> supervisor;
        bool owned_thread{}, stop_with_pool{};
#if WORKERS_ENABLE_PROCESS_RUNTIME
        bool process_observed{};
        std::optional<process::ProcessExit> process_exit;
#endif
    };
    struct Worker { WorkerSnapshot view; WorkerSpec spec; std::shared_ptr<Counter> outstanding = std::make_shared<Counter>(0); };
    RuntimeOptions options;
    detail::HostFactory default_host;
#if WORKERS_ENABLE_PROCESS_RUNTIME
    detail::ProcessFactory default_process;
#endif
    static bool matches_affinity(const Context& c, const std::vector<std::size_t>& requested) {
        if (requested.empty()) return true;
        if (c.view.spec.affinity != requested) return false;
        // Existing filters require the declared layout, not a silently
        // reduced mask. Custom providers retain their declaration contract.
        if (!c.affinity_members) return true;
        for (auto cpu : requested) {
            bool present=false;
            for (const auto& member : *c.affinity_members)
                if (std::find(member.begin(),member.end(),cpu)!=member.end()) { present=true; break; }
            if (!present) return false;
        }
        return true;
    }
    static bool execution_available(const Context& c) {
        if (const auto* body = dynamic_cast<const detail::HostBodyLease*>(c.lease.get())) return body->running();
#if WORKERS_ENABLE_PROCESS_RUNTIME
        // Call only with context transition excluded. This is an internal
        // non-callback observation; ProcessWorker retains sole reap ownership.
        if (const auto* group = dynamic_cast<const detail::ProcessGroupLease*>(c.lease.get())) return group->running();
        const auto* process = dynamic_cast<const detail::ProcessLease*>(c.lease.get());
        return !process || process->running();
#else
        return true;
#endif
    }
    detail::DeadlineService deadlines;
    const std::uint64_t owner{next_owner.next_or_throw()};
    const DomainId root{owner, 1};
    detail::IdentitySequence serial{2};
    mutable std::mutex mutex;
    std::atomic<int> mutating{0};
    bool closing{}, closed{};
    std::map<std::uint64_t, Domain> domains;
    std::map<std::uint64_t, Context> contexts;
    std::map<std::uint64_t, Worker> workers;

    explicit Impl(RuntimeOptions opts) : options(std::move(opts)) {
        if (!options.default_task_timeout.valid()) throw std::invalid_argument("Invalid default task timeout");
        if (!options.max_depth || !options.max_children || !options.max_domains || !options.max_contexts || !options.max_workers_per_context || !options.max_processes)
            throw std::invalid_argument("Runtime limits must be positive");
        domains.emplace(1, Domain{{root, {}, 0}, {}});
    }
    template<class IdT, class Map> auto find(IdT id, Map& map) const {
        return id.owner_ == owner ? map.find(id.serial_) : map.end();
    }
    template<class IdT> Result<IdT> mint() {
        auto value = serial.next();
        if (!value) return error(EC::resource_exhausted);
        return IdT(owner, *value);
    }
    Status validate_context(DomainId domain, const ContextSpec& spec, bool body = false) {
        if (find(domain, domains) == domains.end()) return error(EC::stale_handle);
        if (!spec.lanes || !spec.processes || !spec.max_outstanding || spec.max_startup_retries > 64) return error(EC::invalid_configuration);
        if ((spec.placement == Placement::host && spec.lanes > 1 && spec.affinity.size() > spec.lanes) || !Workers::detail::valid_affinity(spec.affinity)) return error(EC::invalid_configuration);
        bool supports_child_affinity = false;
#if WORKERS_ENABLE_PROCESS_RUNTIME
        supports_child_affinity = options.process_factory.mode() == Selection::Default &&
            (spec.placement == Placement::child || (body && spec.placement == Placement::process_group));
#endif
        if (!spec.affinity.empty() && spec.placement != Placement::host && !supports_child_affinity)
            return error(EC::unsupported_feature);
        if (!spec.timeout.thread.task.valid()) return error(EC::invalid_configuration);
        bool supports_process_timing = false;
#if WORKERS_ENABLE_PROCESS_RUNTIME
        supports_process_timing = (spec.placement == Placement::child || (body && spec.placement == Placement::process_group)) && options.process_factory.mode() == Selection::Default;
#endif
        if ((!supports_process_timing && spec.timeout.process.specified()) || spec.timeout.transport.specified()) return error(EC::unsupported_feature);
        if (spec.transport && !spec.transport->max_message_bytes) return error(EC::invalid_configuration);
        switch (spec.placement) {
            case Placement::host:
                if (spec.processes != 1 || !spec.executable.empty() || !spec.arguments.empty() ||
                    (spec.thread_type != ThreadType::pooled && spec.thread_type != ThreadType::dedicated) ||
                    (spec.thread_type == ThreadType::dedicated && spec.lanes != 1)) return error(EC::invalid_configuration);
                break;
            case Placement::child:
                if (spec.processes != 1 || (body ? (!spec.executable.empty() || !spec.arguments.empty()) : spec.executable.empty()))
                    return error(EC::invalid_configuration);
                break;
            case Placement::process_group:
                if (body ? (!spec.executable.empty() || !spec.arguments.empty()) : spec.executable.empty()) return error(EC::invalid_configuration);
                break;
            case Placement::custom: break;
            default: return error(EC::invalid_configuration);
        }
        if (spec.cgroup.specified()) {
            auto status = detail::CgroupAccess::validate_target(spec.cgroup, spec.placement);
            if (!status) return status;
        }
        if (spec.cgroup.specified() && (spec.isolation != IsolationRequirement::required ||
            (spec.placement != Placement::host && spec.placement != Placement::child && !body)))
            return error(EC::unsupported_feature, Phase::configuration);
        if (spec.isolation != IsolationRequirement::none) {
            if (spec.isolation != IsolationRequirement::required && spec.isolation != IsolationRequirement::provider_managed)
                return error(EC::invalid_configuration);
            if (spec.placement != Placement::child && spec.placement != Placement::process_group &&
                !(spec.placement == Placement::host && spec.cgroup.specified()))
                return error(EC::invalid_configuration);
        }
        if (contexts.size() >= options.max_contexts) return error(EC::resource_exhausted);
        if (spec.placement == Placement::child || spec.placement == Placement::process_group) {
            auto remaining = options.max_processes;
            for (const auto& [key, c] : contexts) {
                if (c.view.spec.placement == Placement::child || c.view.spec.placement == Placement::process_group) remaining -= c.view.spec.processes;
            }
            if (spec.processes > remaining) return error(EC::resource_exhausted);
        }
        return {};
    }
    context_result_t add_context(DomainId domain, ContextSpec spec) {
        if (spec.cgroup.specified() && spec.isolation == IsolationRequirement::none)
            spec.isolation = IsolationRequirement::required;
        auto status = validate_context(domain, spec);
        if (!status) return status;
        std::shared_ptr<detail::CgroupUse> use;
        if (spec.cgroup.specified()) {
            auto reserved = detail::CgroupAccess::reserve(spec.cgroup);
            if (!reserved) return reserved.status();
            use = std::move(reserved).value();
        }
        auto id = mint<ContextId>();
        if (!id) return id.status();
        auto [it, inserted] = contexts.emplace(id.value().serial_, Context{{id.value(), domain, State::created, 0, {}, std::move(spec)}, {}, false});
        it->second.cgroup_use = std::move(use);
        return id;
    }
    worker_result_t add_worker(ContextId context, WorkerSpec spec) {
        auto c = find(context, contexts);
        if (c == contexts.end()) return error(EC::stale_handle);
        if (c->second.private_context || spec.standalone_thread || spec.owner_pool) return error(EC::invalid_state);
        if (c->second.view.state == State::cleanup_pending) return error(EC::invalid_state);
        std::size_t count{};
        for (const auto& [key, w] : workers) if (w.view.context == context) ++count;
        if (count >= options.max_workers_per_context) return error(EC::resource_exhausted);
        auto id = mint<WorkerId>();
        if (!id) return id.status();
        workers.emplace(id.value().serial_, Worker{{id.value(), context, State::created}, std::move(spec)});
        return id;
    }
    ComponentSelection<ExecutionFactory>& selection(Placement placement) {
        if (placement == Placement::host) return options.host_factory;
        if (placement == Placement::custom) return options.custom_factory;
        return options.process_factory;
    }
    // No application code is invoked while the record mutex is held. The
    // graph claim keeps records stable and a context claim serializes its lease.
    Status stop_context(Context& c, bool rollback = false) {
        {
            std::lock_guard lock(mutex);
            c.view.state = State::stopping;
            c.view.isolation_evidence = IsolationEvidence::none;
            c.view.transport_ready = false;
            c.view.local_thread_type.reset();
            c.view.scheduling_supported = false;
            c.startup_retryable = false;
            if (!rollback) {
                for (auto& [key, w] : workers) if (w.view.context == c.view.id && w.view.state != State::stopped) w.view.state = State::stopping;
            }
        }
        Status result;
        // Graph membership is stable under the caller's claim. Each child
        // lease is independently claimed; callbacks never run under mutex.
        for (auto& [key, child] : contexts) {
            if (child.supervisor != c.view.id || (!child.owned_thread && !child.stop_with_pool)) continue;
            ContextClaim claim(mutex, child.active);
            if (!claim.acquired) { result = error(EC::busy, Phase::cleanup); break; }
            if (auto* body = dynamic_cast<detail::HostBodyLease*>(child.lease.get())) {
                ExecutingScope scope(this);
                body->request_stop();
            }
        }
        if (result) for (auto& [key, child] : contexts) {
            if (child.supervisor != c.view.id || !child.owned_thread) continue;
            ContextClaim claim(mutex, child.active);
            if (!claim.acquired) { result = error(EC::busy, Phase::cleanup); break; }
            result = stop_context(child);
            if (!result) break;
        }
        if (result && c.transport) {
            try { result = c.transport->close(); }
            catch (...) { result = error(EC::component_error, Phase::cleanup); }
            if (result) c.transport.reset();
        }
        if (result && c.lease) {
            try {
                if (dynamic_cast<detail::HostBodyLease*>(c.lease.get())) {
                    ExecutingScope scope(this);
                    result = c.lease->stop();
                } else result = c.lease->stop();
            }
            catch (...) { result = error(EC::component_error, Phase::cleanup); }
        }
        if (const auto* body = dynamic_cast<const detail::HostBodyLease*>(c.lease.get())) c.body_completion = body->result();
#if WORKERS_ENABLE_PROCESS_RUNTIME
        if (const auto* group = dynamic_cast<const detail::ProcessGroupLease*>(c.lease.get())) c.body_completion = group->body_result();
        if (const auto* process = dynamic_cast<const detail::ProcessLease*>(c.lease.get())) {
            c.process_exit = process->exit();
            if (c.body) c.body_completion = process->body_result();
        }
#endif
        if (result && c.outstanding->load()) result = error(EC::component_error, Phase::cleanup);
        if (result) {
            c.lease.reset();
            if (c.policy) {
                try { result = c.policy->release(); }
                catch (...) { result = error(EC::component_error, Phase::cleanup); }
                if (result) c.policy.reset();
            }
        }
        std::lock_guard lock(mutex);
        c.view.last_status = result;
        c.view.state = result ? State::stopped : State::cleanup_pending;
        if (!rollback) {
            for (auto& [key, w] : workers) if (w.view.context == c.view.id && w.view.state == State::stopping) w.view.state = c.view.state;
        }
        return result ? result : error(EC::cleanup_pending, Phase::cleanup);
    }
    Status start_context(Context& c, bool recovery = false) {
        {
            std::lock_guard lock(mutex);
            if (c.view.state == State::ready) return execution_available(c) ? Status{} : error(EC::invalid_state);
            if (c.view.state == State::cleanup_pending) return error(EC::invalid_state);
            if (c.view.incarnation == std::numeric_limits<std::uint64_t>::max()) return error(EC::resource_exhausted);
            if (!recovery) c.view.startup_retries = 0;
            else ++c.view.startup_retries;
            c.startup_retryable = false;
            c.view.state = State::starting;
            ++c.view.incarnation;
            c.body_completion.reset();
            c.affinity_members.reset();
#if WORKERS_ENABLE_PROCESS_RUNTIME
            c.process_observed = false;
            c.process_exit.reset();
#endif
        }
        Status result;
        bool retryable = false;
        auto& selected = selection(c.view.spec.placement);
        auto* factory = selected.get();
        if (!factory && c.view.spec.placement == Placement::host && selected.mode() == Selection::Default) factory = &default_host;
#if WORKERS_ENABLE_PROCESS_RUNTIME
        if (!factory && (c.view.spec.placement == Placement::child || (c.body && c.view.spec.placement == Placement::process_group)) && selected.mode() == Selection::Default) factory = &default_process;
#endif
        bool body_factory = c.view.spec.placement == Placement::host && factory == &default_host;
#if WORKERS_ENABLE_PROCESS_RUNTIME
        body_factory = body_factory || ((c.view.spec.placement == Placement::child || c.view.spec.placement == Placement::process_group) && factory == &default_process);
#endif
        if ((c.view.spec.cgroup.specified() &&
            !(factory == &default_host && c.view.spec.placement == Placement::host) &&
            !(body_factory && (c.body || c.view.spec.placement == Placement::child))) ||
            (!c.view.spec.affinity.empty() && c.view.spec.placement == Placement::child && !body_factory)) {
            result = error(EC::unsupported_feature, Phase::configuration);
        } else if (c.body && (!body_factory || (c.view.spec.isolation != IsolationRequirement::none && !c.view.spec.cgroup.specified()) ||
            c.view.spec.transport || c.view.spec.lanes != 1 || c.view.spec.timeout.thread.task.specified())) {
            result = error(EC::unsupported_feature, Phase::configuration);
        } else if (c.view.spec.isolation == IsolationRequirement::required && !c.view.spec.cgroup.specified()) {
            // No independent verifier for other required policies is integrated.
            result = error(EC::unsupported_feature, Phase::configuration);
        } else if (!factory) {
            result = error(selected.mode() == Selection::Owned ? EC::invalid_configuration : EC::unsupported_feature, Phase::configuration);
        } else {
            try {
                result = factory->validate(c.view.spec);
                auto& transport_selection = options.transport_factory;
                auto* transport_factory = transport_selection.get();
                if (result && c.view.spec.transport) {
                    if (!transport_factory) result = error(transport_selection.mode() == Selection::Owned ? EC::invalid_configuration : EC::unsupported_feature, Phase::configuration);
                    else result = transport_factory->validate(*c.view.spec.transport);
                }
                if (result && c.view.spec.isolation == IsolationRequirement::provider_managed) {
                    auto& provider_selection = options.isolation_provider;
                    auto* provider = provider_selection.get();
                    if (!provider) result = error(provider_selection.mode() == Selection::Owned ? EC::invalid_configuration : EC::unsupported_feature, Phase::configuration);
                    else {
                        auto policy = provider->prepare(c.view.spec);
                        if (!policy) result = policy.status();
                        else if (!policy.value()) result = error(EC::component_error, Phase::provision);
                        else c.policy = std::move(policy).value();
                    }
                }
                if (result) {
                    auto lease = [&]() -> lease_provision_t {
#if WORKERS_ENABLE_PROCESS_RUNTIME
                        if (c.body && factory == &default_process) {
                            process::ProcessSpec spec;
                            spec.timeout = c.view.spec.timeout;
                            if (c.view.spec.placement == Placement::process_group)
                                return std::unique_ptr<ExecutionLease>(std::make_unique<detail::ProcessGroupLease>(std::move(spec), c.view.spec.processes,
                                    [body = c.body] { body(std::stop_token{}); }, c.view.spec.cgroup, c.view.spec.affinity, c.view.spec.strict_affinity));
                            return std::unique_ptr<ExecutionLease>(std::make_unique<detail::ProcessLease>(std::move(spec),
                                [body = c.body] { body(std::stop_token{}); }, c.view.spec.cgroup, c.view.spec.affinity, c.view.spec.strict_affinity));
                        }
#endif
                        if (c.body) return std::unique_ptr<ExecutionLease>(std::make_unique<detail::HostBodyLease>(c.view.spec,
                            [this, body = c.body](std::stop_token token) {
                                ExecutingScope scope(this);
                                body(token);
                            }));
                        return c.policy ? factory->provision_with_policy(c.view.spec, *c.policy) : factory->provision(c.view.spec);
                    }();
                    if (!lease) result = lease.status();
                    else if (!lease.value()) result = error(EC::component_error, Phase::provision);
                    else {
                        c.lease = std::move(lease).value();
                        result = c.lease->start();
#if WORKERS_ENABLE_PROCESS_RUNTIME
                        c.process_observed = result && dynamic_cast<detail::ProcessLease*>(c.lease.get()) != nullptr;
#endif
                        retryable = result.code == EC::startup_failed && result.phase == Phase::startup;
                        if (result && c.policy) result = c.policy->verify(*c.lease);
                        if (result && c.view.spec.transport) {
                            auto session = transport_factory->provision({c.view.id, c.view.domain, c.view.incarnation}, *c.view.spec.transport, *c.lease);
                            if (!session) result = session.status();
                            else if (!session.value()) result = error(EC::component_error, Phase::provision);
                            else {
                                c.transport = std::move(session).value();
                                result = c.transport->start();
                            }
                        }
                    }
                }
            } catch (...) { result = error(EC::component_error, Phase::startup); }
        }
        std::optional<ThreadType> local_type;
        bool scheduling_supported = false;
        if (result && c.view.spec.placement == Placement::host) {
            const auto verify_local = [&](const auto& lease) {
                if (local_type != c.view.spec.thread_type ||
                    (!c.view.spec.affinity.empty() && !std::ranges::equal(lease.affinity(), c.view.spec.affinity))) {
                    result = error(EC::component_error, Phase::startup);
                    local_type.reset();
                }
            };
            if (auto* local = dynamic_cast<LocalExecutionLease*>(c.lease.get())) {
                local_type = local->thread_type();
                scheduling_supported = local->supports_scheduling();
                verify_local(*local);
            } else if (auto* body = dynamic_cast<detail::HostBodyLease*>(c.lease.get())) {
                local_type = body->thread_type();
                verify_local(*body);
            } else if (!c.view.spec.affinity.empty()) {
                result = error(EC::unsupported_feature, Phase::startup);
            }
        }
        if (!result && (c.lease || c.policy || c.transport)) {
            auto cleanup = stop_context(c, true);
            if (!cleanup) return cleanup;
        }
        std::optional<detail::AffinityMembers> observed;
        if (result) {
            if (auto* host = dynamic_cast<detail::HostLease*>(c.lease.get())) observed = host->take_affinity();
            else if (auto* body = dynamic_cast<detail::HostBodyLease*>(c.lease.get())) observed = body->take_affinity();
#if WORKERS_ENABLE_PROCESS_RUNTIME
            else if (auto* child = dynamic_cast<detail::ProcessLease*>(c.lease.get()); child) observed = child->take_affinity();
            else if (auto* group = dynamic_cast<detail::ProcessGroupLease*>(c.lease.get())) observed = group->take_affinity();
#endif
        }
        if (observed && (observed->empty() || observed->front().empty())) observed.reset();
        {
            std::lock_guard lock(mutex);
            c.affinity_members = std::move(observed);
            c.view.local_thread_type = local_type;
            c.view.scheduling_supported = result && scheduling_supported;
            c.startup_retryable = retryable;
            c.view.state = result ? State::ready : State::failed;
            c.view.isolation_evidence = result && c.view.spec.cgroup.specified() ? IsolationEvidence::cgroup_verified_at_start :
                result && c.policy ? IsolationEvidence::provider_declared : IsolationEvidence::none;
            c.view.transport_ready = result && bool(c.transport);
            c.view.last_status = result;
        }
        // A warning is a distinct typed diagnostic, never a failed Status.
        // No record mutex is held; the context claim excludes transitions.
        if (result && c.affinity_members && options.error_handlers) {
            try {
                auto report = detail::affinity_report(c.view.id, c.view.spec, *c.affinity_members);
                auto handlers = options.error_handlers->snapshot();
                for (const auto& warning : report.warnings) for (const auto& handler : handlers) {
                    try { AffinityDiagnostic diagnostic(warning); handler->invoke(diagnostic); } catch (...) {}
                }
            } catch (...) {}
        }
        return result;
    }
};

Runtime::Runtime(RuntimeOptions options) : impl_(std::make_unique<Impl>(std::move(options))) {}
Runtime::~Runtime() noexcept {
    // A nonconforming backend may prevent destruction from completing; never
    // silently discard an unresolved lease. Explicit close allows diagnosis.
    while (!close()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
}
DomainId Runtime::root() const noexcept { return impl_->root; }
timeout_result_t Runtime::task_timeout(std::optional<WorkerId> worker) const {
    const auto fallback = impl_->options.default_task_timeout.or_else(ThreadTimeoutOptions::default_task);
    if (!worker) return fallback;
    std::lock_guard lock(impl_->mutex);
    const auto found = impl_->find(*worker, impl_->workers);
    if (found == impl_->workers.end()) return error(EC::stale_handle);
    const auto& context = impl_->contexts.at(found->second.view.context.serial_);
    return context.view.spec.timeout.thread.task.or_else(fallback);
}

domain_result_t Runtime::create_domain(DomainId parent, DomainSpec spec) {
    Claim claim(impl_->mutating); if (!claim.acquired) return error(EC::busy);
    std::lock_guard lock(impl_->mutex);
    if (impl_->closing) return error(EC::invalid_state);
    auto p = impl_->find(parent, impl_->domains);
    if (p == impl_->domains.end()) return error(EC::stale_handle);
    if (p->second.view.depth >= impl_->options.max_depth || impl_->domains.size() - 1 >= impl_->options.max_domains) return error(EC::resource_exhausted);
    std::size_t children{};
    for (const auto& [key, d] : impl_->domains) if (d.view.parent == parent) ++children;
    if (children >= impl_->options.max_children) return error(EC::resource_exhausted);
    auto id = impl_->mint<DomainId>();
    if (!id) return id.status();
    impl_->domains.emplace(id.value().serial_, Impl::Domain{{id.value(), parent, p->second.view.depth + 1}, std::move(spec)});
    return id;
}
context_result_t Runtime::create_context(DomainId domain, ContextSpec spec) {
    Claim claim(impl_->mutating); if (!claim.acquired) return error(EC::busy);
    std::lock_guard lock(impl_->mutex);
    if (impl_->closing) return error(EC::invalid_state);
    return impl_->add_context(domain, std::move(spec));
}
worker_result_t Runtime::create_worker(ContextId context, WorkerSpec spec) {
    Claim claim(impl_->mutating); if (!claim.acquired) return error(EC::busy);
    std::lock_guard lock(impl_->mutex);
    if (impl_->closing) return error(EC::invalid_state);
    return impl_->add_worker(context, std::move(spec));
}
worker_result_t Runtime::create_worker(WorkerPlan plan) { return create_worker(std::move(plan), {}); }
worker_result_t Runtime::create_worker(WorkerPlan plan, std::function<void(std::stop_token)> body, bool cooperative) {
    if (plan.context.cgroup.specified() && plan.context.isolation == IsolationRequirement::none)
        plan.context.isolation = IsolationRequirement::required;
    bool body_placement = plan.context.placement == Placement::host;
#if WORKERS_ENABLE_PROCESS_RUNTIME
    body_placement = body_placement || ((plan.context.placement == Placement::child || plan.context.placement == Placement::process_group) && !cooperative);
#else
    (void)cooperative;
#endif
    if (body && (!body_placement || plan.context.lanes != 1 ||
        (plan.context.isolation != IsolationRequirement::none && !plan.context.cgroup.specified()) || plan.context.transport ||
        plan.context.timeout.thread.task.specified())) return error(EC::unsupported_feature, Phase::configuration);
    Claim claim(impl_->mutating); if (!claim.acquired) return error(EC::busy);
    std::lock_guard lock(impl_->mutex);
    if (impl_->closing) return error(EC::invalid_state);
    std::optional<ContextId> supervisor;
    if (plan.worker.standalone_thread && (!body || plan.context.placement != Placement::host))
        return error(EC::invalid_configuration);
    if (plan.worker.owner_pool) {
        if (!plan.worker.standalone_thread) return error(EC::invalid_configuration);
        auto parent = impl_->find(*plan.worker.owner_pool, impl_->workers);
        if (parent == impl_->workers.end()) return error(EC::stale_handle);
        auto& pool = impl_->contexts.at(parent->second.view.context.serial_);
        if (pool.active || pool.view.state != State::ready || pool.body || !pool.private_context ||
            !dynamic_cast<detail::HostLease*>(pool.lease.get())) return error(EC::invalid_state);
        if (pool.view.spec.cgroup.specified()) {
            if (plan.context.cgroup.specified()) return error(EC::invalid_configuration);
            plan.context.cgroup = pool.view.spec.cgroup;
            plan.context.isolation = IsolationRequirement::required;
        }
        supervisor = pool.view.id;
    }
    auto valid = impl_->validate_context(plan.domain, plan.context, bool(body));
    if (!valid) return valid;
    std::shared_ptr<detail::CgroupUse> cgroup_use;
    if (plan.context.cgroup.specified()) {
        auto reserved = detail::CgroupAccess::reserve(plan.context.cgroup);
        if (!reserved) return reserved.status();
        cgroup_use = std::move(reserved).value();
    }
    auto ctx = impl_->mint<ContextId>();
    if (!ctx) return ctx.status();
    auto w = impl_->mint<WorkerId>();
    if (!w) return w.status();
    // Stage both allocations before publishing either record. With integral
    // keys and equal default allocators, node transfer does not allocate.
    decltype(impl_->contexts) staged_context;
    decltype(impl_->workers) staged_worker;
    staged_context.emplace(ctx.value().serial_, Impl::Context{{ctx.value(), plan.domain, State::created, 0, {}, std::move(plan.context)}, {}, true});
    staged_worker.emplace(w.value().serial_, Impl::Worker{{w.value(), ctx.value(), State::created}, std::move(plan.worker)});
    staged_context.begin()->second.body = std::move(body);
    staged_context.begin()->second.supervisor = supervisor;
    staged_context.begin()->second.owned_thread = supervisor.has_value();
    staged_context.begin()->second.cgroup_use = std::move(cgroup_use);
    impl_->contexts.merge(staged_context);
    impl_->workers.merge(staged_worker);
    return w;
}
domain_snapshot_t Runtime::snapshot(DomainId id) const {
    std::lock_guard lock(impl_->mutex); auto it = impl_->find(id, impl_->domains);
    if (it == impl_->domains.end()) return error(EC::stale_handle);
    return it->second.view;
}
context_snapshot_t Runtime::snapshot(ContextId id) const {
    std::lock_guard lock(impl_->mutex); auto it = impl_->find(id, impl_->contexts);
    if (it == impl_->contexts.end()) return error(EC::stale_handle);
    return it->second.view;
}
worker_snapshot_t Runtime::snapshot(WorkerId id) const {
    std::lock_guard lock(impl_->mutex); auto it = impl_->find(id, impl_->workers);
    if (it == impl_->workers.end()) return error(EC::stale_handle);
    return it->second.view;
}
Result<std::vector<std::size_t>> Runtime::requested_affinity(WorkerId id) const {
    std::lock_guard lock(impl_->mutex);
    const auto w = impl_->find(id, impl_->workers);
    if (w == impl_->workers.end()) return error(EC::stale_handle);
    return impl_->contexts.at(w->second.view.context.serial_).view.spec.affinity;
}
Result<AffinityReport> Runtime::affinity_report(WorkerId id) const {
    std::lock_guard lock(impl_->mutex);
    const auto w = impl_->find(id, impl_->workers);
    if (w == impl_->workers.end()) return error(EC::stale_handle);
    const auto& c = impl_->contexts.at(w->second.view.context.serial_);
    if (c.active) return error(EC::busy);
    if (!c.affinity_members) return error(EC::unsupported_feature);
    return detail::affinity_report(c.view.id, c.view.spec, *c.affinity_members);
}
Result<std::optional<Status>> Runtime::body_result(WorkerId id) const {
    Claim claim(impl_->mutating, true);
    if (!claim.acquired) return error(EC::busy);
    std::lock_guard lock(impl_->mutex);
    const auto w = impl_->find(id, impl_->workers);
    if (w == impl_->workers.end()) return error(EC::stale_handle);
    const auto& c = impl_->contexts.at(w->second.view.context.serial_);
    if (c.active) return error(EC::busy);
    if (!c.body) return error(EC::unsupported_feature);
    if (const auto* body = dynamic_cast<const detail::HostBodyLease*>(c.lease.get())) return body->result();
#if WORKERS_ENABLE_PROCESS_RUNTIME
    if (const auto* group = dynamic_cast<const detail::ProcessGroupLease*>(c.lease.get())) return group->body_result();
    if (const auto* body = dynamic_cast<const detail::ProcessLease*>(c.lease.get())) return body->body_result();
#endif
    return c.body_completion;
}
#if WORKERS_ENABLE_PROCESS_RUNTIME
Result<std::optional<process::ProcessExit>> Runtime::process_exit(WorkerId id) const {
    Claim claim(impl_->mutating, true);
    if (!claim.acquired) return error(EC::busy);
    std::lock_guard lock(impl_->mutex);
    const auto w = impl_->find(id, impl_->workers);
    if (w == impl_->workers.end()) return error(EC::stale_handle);
    const auto& c = impl_->contexts.at(w->second.view.context.serial_);
    if (c.active) return error(EC::busy);
    if (!c.process_observed) return error(EC::unsupported_feature);
    if (const auto* process = dynamic_cast<const detail::ProcessLease*>(c.lease.get())) {
        auto observed = process->exit();
        if (!observed && process->failed())
            return error(c.view.state == State::cleanup_pending ? EC::cleanup_pending : EC::boundary_lost);
        return observed;
    }
    return c.process_exit;
}
#endif
worker_result_t Runtime::try_get_worker(WorkerSelectionOptions options) const {
    return select_worker(std::move(options), false);
}
worker_result_t Runtime::select_worker(WorkerSelectionOptions options, bool local_only, std::uint64_t* incarnation) const {
    // Pin graph and component ownership across the callback without holding
    // the record mutex. Context transitions may still proceed independently.
    Claim claim(impl_->mutating, true);
    if (!claim.acquired) return error(EC::busy);
    std::unique_lock lock(impl_->mutex);
    if (impl_->closing) return error(EC::invalid_state);
    if (options.domain && impl_->find(*options.domain, impl_->domains) == impl_->domains.end()) return error(EC::stale_handle);
    if (options.lanes && !*options.lanes) return error(EC::invalid_configuration);
    if (!Workers::detail::valid_affinity(options.affinity)) return error(EC::invalid_configuration);
    if (options.placement) {
        switch (*options.placement) {
            case Placement::host: case Placement::child: case Placement::process_group: case Placement::custom: break;
            default: return error(EC::invalid_configuration);
        }
    }
    // Provider declarations are never eligible for independently verified isolation.
    if (options.isolation == IsolationRequirement::required) return error(EC::unsupported_feature);
    if (options.thread_type && *options.thread_type != ThreadType::dedicated && *options.thread_type != ThreadType::pooled) return error(EC::invalid_configuration);
    if (options.isolation && *options.isolation != IsolationRequirement::none &&
        *options.isolation != IsolationRequirement::provider_managed) return error(EC::invalid_configuration);
    const auto& selected = impl_->options.scheduler;
    auto* scheduler = selected.get();
    if (selected.mode() == Selection::Disabled) return error(EC::unsupported_feature);
    if (selected.mode() == Selection::Owned && !scheduler) return error(EC::invalid_configuration);
    std::vector<WorkerCandidate> candidates;
    bool saturated = false;
    for (const auto& [key, w] : impl_->workers) {
        if (w.view.state != State::ready || w.spec.standalone_thread) continue;
        const auto& c = impl_->contexts.at(w.view.context.serial_);
        if (c.active || c.view.state != State::ready || !Impl::execution_available(c)) continue;
        if (local_only && (!c.view.local_thread_type || c.body)) continue;
        // Threaded resource pools require an explicit worker handle for task admission.
        if (c.view.spec.placement == Placement::host && c.view.spec.cgroup.specified()) continue;
        if (options.thread_type && c.view.local_thread_type != options.thread_type) continue;
        if (!options.affinity.empty() && (!c.view.local_thread_type || !Impl::matches_affinity(c, options.affinity))) continue;
        if (options.require_scheduling && !c.view.scheduling_supported) continue;
        if (options.domain && c.view.domain != *options.domain) continue;
        if (options.placement && c.view.spec.placement != *options.placement) continue;
        if (options.lanes && c.view.spec.lanes != *options.lanes) continue;
        if (options.isolation && c.view.spec.isolation != *options.isolation) continue;
        if (local_only && c.outstanding->load() >= c.view.spec.max_outstanding) {
            saturated = true;
            continue;
        }
        if (!scheduler) {
            if (incarnation) *incarnation = c.view.incarnation;
            return w.view.id;
        }
        candidates.push_back({w.view.id, c.view.id, c.view.domain, c.view.incarnation,
                              c.view.spec.placement, c.view.spec.lanes});
    }
    if (candidates.empty()) return error(saturated ? EC::resource_exhausted : EC::worker_unavailable);
    lock.unlock();
    worker_selection_t choice = error(EC::component_error);
    try { choice = scheduler->select(candidates); }
    catch (...) { return error(EC::component_error); }
    if (!choice) return choice.status();
    auto candidate = std::find_if(candidates.begin(), candidates.end(), [&](const auto& entry) {
        return entry.worker == choice.value();
    });
    if (candidate == candidates.end()) return error(EC::component_error);
    lock.lock();
    // Graph records cannot be removed during the claim. Recheck readiness
    // and incarnation, since the backend may have stopped/restarted.
    const auto& w = impl_->workers.at(candidate->worker.serial_);
    const auto& c = impl_->contexts.at(candidate->context.serial_);
    if (w.view.state != State::ready || c.active || c.view.state != State::ready ||
        c.view.incarnation != candidate->incarnation || !Impl::execution_available(c)) return error(EC::worker_unavailable);
    if (incarnation) *incarnation = c.view.incarnation;
    return choice;
}
request_id_result_t Runtime::push_local(PushOptions options, std::packaged_task<void()> task, std::function<void()> expire) {
    if (options.placement && *options.placement != Placement::host) return error(EC::unsupported_feature);
    if (options.isolation && *options.isolation != IsolationRequirement::none &&
        !(options.worker && *options.isolation == IsolationRequirement::required)) return error(EC::unsupported_feature);
    if ((options.lanes && !*options.lanes) || (options.thread_type && *options.thread_type != ThreadType::dedicated && *options.thread_type != ThreadType::pooled))
        return error(EC::invalid_configuration);
    if (!Workers::detail::valid_priority(options.priority) || !Workers::detail::valid_affinity(options.affinity))
        return error(EC::invalid_configuration);
    SchedulingOptions scheduling{options.priority, options.routing_key, options.strict_routing};
    const bool configured = Workers::detail::has_scheduling(scheduling);
    WorkerSelectionOptions filter{options.domain, Placement::host, options.lanes, options.thread_type,
                                  IsolationRequirement::none, options.affinity, configured};
    std::uint64_t incarnation{};
    worker_result_t chosen = options.worker ? worker_result_t(*options.worker) : select_worker(filter, true, &incarnation);
    if (!chosen) return chosen.status();
    Claim claim(impl_->mutating, true);
    if (!claim.acquired) return error(EC::busy);
    if (impl_->closing) return error(EC::invalid_state);
    auto w = impl_->find(chosen.value(), impl_->workers);
    if (w == impl_->workers.end()) return error(EC::stale_handle);
    auto& c = impl_->contexts.at(w->second.view.context.serial_);
    ContextClaim context(impl_->mutex, c.active);
    if (!context.acquired) return error(EC::busy);
    if (w->second.view.state != State::ready || c.view.state != State::ready ||
        (!options.worker && c.view.incarnation != incarnation)) return error(EC::worker_unavailable);
    if (options.domain && impl_->find(*options.domain, impl_->domains) == impl_->domains.end()) return error(EC::stale_handle);
    if (c.body || c.view.spec.placement != Placement::host || !c.view.local_thread_type ||
        (c.view.spec.isolation != IsolationRequirement::none &&
         !(options.worker && c.view.spec.cgroup.specified() && c.view.spec.isolation == IsolationRequirement::required)))
        return error(EC::unsupported_feature);
    if ((options.isolation && *options.isolation != c.view.spec.isolation) ||
        (options.domain && *options.domain != c.view.domain) || (options.lanes && *options.lanes != c.view.spec.lanes) ||
        (options.thread_type && options.thread_type != c.view.local_thread_type) ||
        !Impl::matches_affinity(c, options.affinity)) return error(EC::worker_unavailable);
    if (configured && !c.view.scheduling_supported) return error(EC::unsupported_feature);
    if (c.outstanding->load() >= c.view.spec.max_outstanding) return error(EC::resource_exhausted);
    auto* local = dynamic_cast<LocalExecutionLease*>(c.lease.get());
    if (!local) return error(EC::unsupported_feature);
    auto id = impl_->mint<RequestId>();
    if (!id) return id.status();
    std::shared_ptr<void> timer;
    if (options.deadline) {
        if (*options.deadline <= std::chrono::steady_clock::now()) return error(EC::deadline_exceeded);
        try {
            timer = impl_->deadlines.arm(*options.deadline, [owner = impl_.get(), expire = std::move(expire)] {
                ExecutingScope scope(owner);
                expire();
            });
        } catch (...) { return error(EC::component_error); }
    }
    auto permit = std::make_unique<AdmissionPermit>(c.outstanding, w->second.outstanding);
    std::packaged_task<void()> guarded([owner = impl_.get(), permit = std::move(permit), task = std::move(task), timer = std::move(timer)]() mutable {
        ExecutingScope scope(owner);
        // Release only after execution and the original callable are retired.
        task();
        task = {};
        timer.reset();
        permit.reset();
    });
    try {
        auto admitted = configured ? local->enqueue_with_options(scheduling, std::move(guarded))
                                   : local->enqueue(std::move(guarded));
        if (!admitted) return admitted;
    } catch (...) { return error(EC::component_error); }
    return id;
}
Status Runtime::start(ContextId id) {
    Claim claim(impl_->mutating, true); if (!claim.acquired) return error(EC::busy);
    if (impl_->closing) return error(EC::invalid_state);
    auto c = impl_->find(id, impl_->contexts);
    if (c == impl_->contexts.end()) return error(EC::stale_handle);
    ContextClaim context(impl_->mutex, c->second.active);
    if (!context.acquired) return error(EC::busy);
    if (c->second.owned_thread) {
        std::lock_guard lock(impl_->mutex);
        auto& pool = impl_->contexts.at(c->second.supervisor->serial_);
        if (pool.active || pool.view.state != State::ready) return error(EC::invalid_state);
    }
    return impl_->start_context(c->second);
}
Status Runtime::start(WorkerId id) {
    Claim claim(impl_->mutating, true); if (!claim.acquired) return error(EC::busy);
    if (impl_->closing) return error(EC::invalid_state);
    auto w = impl_->find(id, impl_->workers);
    if (w == impl_->workers.end()) return error(EC::stale_handle);
    auto& c = impl_->contexts.at(w->second.view.context.serial_);
    ContextClaim context(impl_->mutex, c.active);
    if (!context.acquired) return error(EC::busy);
    if (c.owned_thread) {
        std::lock_guard lock(impl_->mutex);
        auto& pool = impl_->contexts.at(c.supervisor->serial_);
        if (pool.active || pool.view.state != State::ready) return error(EC::invalid_state);
    }
    if (c.view.state == State::cleanup_pending) return error(EC::invalid_state);
    if (c.view.state == State::ready && !Impl::execution_available(c)) return error(EC::invalid_state);
    { std::lock_guard lock(impl_->mutex); w->second.view.state = State::starting; }
    auto result = impl_->start_context(c);
    { std::lock_guard lock(impl_->mutex); w->second.view.state = result ? State::ready : (c.view.state == State::cleanup_pending ? State::cleanup_pending : State::failed); }
    return result;
}
Status Runtime::recover_startup(ContextId id) {
    Claim claim(impl_->mutating, true); if (!claim.acquired) return error(EC::busy);
    if (impl_->closing) return error(EC::invalid_state);
    auto entry = impl_->find(id, impl_->contexts);
    if (entry == impl_->contexts.end()) return error(EC::stale_handle);
    auto& c = entry->second;
    ContextClaim context(impl_->mutex, c.active);
    if (!context.acquired) return error(EC::busy);
    if (c.view.state != State::failed || c.lease || !c.startup_retryable) return error(EC::invalid_state);
    if (c.view.startup_retries >= c.view.spec.max_startup_retries) return error(EC::resource_exhausted);
    const auto& selected = impl_->options.supervision;
    auto* policy = selected.get();
    if (selected.mode() == Selection::Disabled) return error(EC::unsupported_feature);
    if (selected.mode() == Selection::Owned && !policy) return error(EC::invalid_configuration);
    if (policy) {
        const StartupFailure event{c.view.id, c.view.domain, c.view.incarnation, c.view.last_status,
                                   c.view.startup_retries, c.view.spec.max_startup_retries};
        recovery_decision_t decision = error(EC::component_error);
        try { decision = policy->decide(event); }
        catch (...) { return error(EC::component_error); }
        if (!decision) return decision.status();
        if (decision.value() == RecoveryDecision::decline) return error(EC::permission_denied);
        if (decision.value() != RecoveryDecision::retry) return error(EC::component_error);
    }
    // The context claim pins the failure and excludes stop/start until this
    // call returns. No graph changes or close can occur during the callback.
    return impl_->start_context(c, true);
}
Status Runtime::supervise_thread(WorkerId pool_id, WorkerId thread_id, bool stop_with_pool) {
    Claim claim(impl_->mutating); if (!claim.acquired) return error(EC::busy);
    std::lock_guard lock(impl_->mutex);
    if (impl_->closing) return error(EC::invalid_state);
    auto p = impl_->find(pool_id, impl_->workers), t = impl_->find(thread_id, impl_->workers);
    if (p == impl_->workers.end() || t == impl_->workers.end()) return error(EC::stale_handle);
    auto& pool = impl_->contexts.at(p->second.view.context.serial_);
    auto& thread = impl_->contexts.at(t->second.view.context.serial_);
    if (pool.body || !pool.private_context || pool.view.state != State::ready ||
        !dynamic_cast<detail::HostLease*>(pool.lease.get()) || !t->second.spec.standalone_thread ||
        thread.view.state != State::ready || thread.owned_thread) return error(EC::invalid_state);
    if (thread.supervisor && thread.supervisor != pool.view.id) return error(EC::busy);
    thread.supervisor = pool.view.id;
    thread.stop_with_pool = stop_with_pool;
    return {};
}
Status Runtime::detach_thread(WorkerId pool_id, WorkerId thread_id) {
    Claim claim(impl_->mutating); if (!claim.acquired) return error(EC::busy);
    std::lock_guard lock(impl_->mutex);
    if (impl_->closing) return error(EC::invalid_state);
    auto p = impl_->find(pool_id, impl_->workers), t = impl_->find(thread_id, impl_->workers);
    if (p == impl_->workers.end() || t == impl_->workers.end()) return error(EC::stale_handle);
    auto& thread = impl_->contexts.at(t->second.view.context.serial_);
    if (thread.supervisor != p->second.view.context || thread.owned_thread) return error(EC::invalid_state);
    thread.supervisor.reset(); thread.stop_with_pool = false;
    return {};
}
Result<ThreadCounts> Runtime::thread_counts(WorkerId id) const {
    Claim claim(impl_->mutating, true); if (!claim.acquired) return error(EC::busy);
    std::lock_guard lock(impl_->mutex);
    auto p = impl_->find(id, impl_->workers);
    if (p == impl_->workers.end()) return error(EC::stale_handle);
    const auto& pool = impl_->contexts.at(p->second.view.context.serial_);
    if (pool.body || pool.view.spec.placement != Placement::host || !pool.private_context)
        return error(EC::invalid_state);
    ThreadCounts counts{pool.view.spec.lanes, 0};
    for (const auto& [key, child] : impl_->contexts) if (child.supervisor == pool.view.id) {
        if (child.owned_thread) ++counts.owned; else ++counts.handled;
    }
    return counts;
}
Status Runtime::stop(ContextId id) {
    if (executing_runtime == impl_.get()) return error(EC::would_deadlock);
    Claim claim(impl_->mutating, true); if (!claim.acquired) return error(EC::busy);
    if (impl_->closed) return error(EC::invalid_state);
    auto c = impl_->find(id, impl_->contexts);
    if (c == impl_->contexts.end()) return error(EC::stale_handle);
    ContextClaim context(impl_->mutex, c->second.active);
    if (!context.acquired) return error(EC::busy);
    return impl_->stop_context(c->second);
}
Status Runtime::stop(WorkerId id) {
    if (executing_runtime == impl_.get()) return error(EC::would_deadlock);
    Claim claim(impl_->mutating, true); if (!claim.acquired) return error(EC::busy);
    if (impl_->closed) return error(EC::invalid_state);
    auto w = impl_->find(id, impl_->workers);
    if (w == impl_->workers.end()) return error(EC::stale_handle);
    auto& c = impl_->contexts.at(w->second.view.context.serial_);
    ContextClaim context(impl_->mutex, c.active);
    if (!context.acquired) return error(EC::busy);
    if (c.private_context) return impl_->stop_context(c);
    if (w->second.outstanding->load()) return error(EC::busy);
    std::lock_guard lock(impl_->mutex); w->second.view.state = State::stopped;
    return {};
}
Status Runtime::remove(DomainId id) {
    Claim claim(impl_->mutating); if (!claim.acquired) return error(EC::busy);
    std::lock_guard lock(impl_->mutex);
    if (impl_->closing) return error(EC::invalid_state);
    auto d = impl_->find(id, impl_->domains);
    if (d == impl_->domains.end()) return error(EC::stale_handle);
    if (id == root()) return error(EC::invalid_state);
    for (const auto& [key, child] : impl_->domains) if (child.view.parent == id) return error(EC::invalid_state);
    for (const auto& [key, c] : impl_->contexts) if (c.view.domain == id) return error(EC::invalid_state);
    impl_->domains.erase(d); return {};
}
Status Runtime::remove(ContextId id) {
    std::function<void(std::stop_token)> retired_body;
    Claim claim(impl_->mutating); if (!claim.acquired) return error(EC::busy);
    std::lock_guard lock(impl_->mutex);
    if (impl_->closing) return error(EC::invalid_state);
    auto c = impl_->find(id, impl_->contexts);
    if (c == impl_->contexts.end()) return error(EC::stale_handle);
    if (!removable(c->second.view.state) || c->second.lease) return error(EC::invalid_state);
    for (const auto& [key, w] : impl_->workers) if (w.view.context == id) return error(EC::invalid_state);
    retired_body = std::move(c->second.body);
    impl_->contexts.erase(c); return {};
}
Status Runtime::remove(WorkerId id) {
    std::function<void(std::stop_token)> retired_body;
    std::vector<std::function<void(std::stop_token)>> retired_children;
    Claim claim(impl_->mutating); if (!claim.acquired) return error(EC::busy);
    std::lock_guard lock(impl_->mutex);
    if (impl_->closing) return error(EC::invalid_state);
    auto w = impl_->find(id, impl_->workers);
    if (w == impl_->workers.end()) return error(EC::stale_handle);
    if (!removable(w->second.view.state) || w->second.outstanding->load()) return error(EC::invalid_state);
    auto c = impl_->contexts.find(w->second.view.context.serial_);
    if (c->second.private_context && (!removable(c->second.view.state) || c->second.lease)) return error(EC::invalid_state);
    if (c->second.private_context) {
        // Owned children must have retired before their parent is removed.
        std::size_t owned{};
        for (const auto& [key, child] : impl_->contexts) if (child.supervisor == c->second.view.id && child.owned_thread) {
            if (!removable(child.view.state) || child.lease) return error(EC::invalid_state);
            ++owned;
        }
        retired_children.reserve(owned);
        for (auto it = impl_->contexts.begin(); it != impl_->contexts.end();) {
            auto& child = it->second;
            if (child.supervisor != c->second.view.id) { ++it; continue; }
            if (!child.owned_thread) { child.supervisor.reset(); child.stop_with_pool = false; ++it; continue; }
            for (auto wi = impl_->workers.begin(); wi != impl_->workers.end();) {
                if (wi->second.view.context == child.view.id) wi = impl_->workers.erase(wi); else ++wi;
            }
            retired_children.push_back(std::move(child.body));
            it = impl_->contexts.erase(it);
        }
        retired_body = std::move(c->second.body);
        impl_->contexts.erase(c);
    }
    impl_->workers.erase(w); return {};
}
bool Runtime::executing_here() const noexcept { return executing_runtime == impl_.get(); }
Status Runtime::close() {
    if (executing_runtime == impl_.get()) return error(EC::would_deadlock);
    Claim claim(impl_->mutating); if (!claim.acquired) return error(EC::busy);
    if (impl_->closed) return {};
    { std::lock_guard lock(impl_->mutex); impl_->closing = true; }
    Status result;
    for (auto& [key, c] : impl_->contexts) {
        auto stopped = impl_->stop_context(c);
        if (!stopped) result = stopped;
    }
    if (result) {
        impl_->deadlines.shutdown();
        for (auto& [key, c] : impl_->contexts) c.cgroup_use.reset();
        impl_->closed = true;
        impl_->options.host_factory = ComponentSelection<ExecutionFactory>::disabled();
        impl_->options.process_factory = ComponentSelection<ExecutionFactory>::disabled();
        impl_->options.custom_factory = ComponentSelection<ExecutionFactory>::disabled();
        impl_->options.scheduler = ComponentSelection<Scheduler>::disabled();
        impl_->options.supervision = ComponentSelection<SupervisorPolicy>::disabled();
        impl_->options.isolation_provider = ComponentSelection<IsolationProvider>::disabled();
        impl_->options.transport_factory = ComponentSelection<TransportFactory>::disabled();
    }
    return result;
}

ErrorDispatchReport Runtime::report_error(Status status) const {
    ErrorDispatchReport report;
    const auto& handlers = impl_->options.error_handlers;
    if (status || !handlers) return report;
    auto snapshot = handlers->snapshot();
    if (snapshot.empty()) return report;
    auto diagnostic = status.error();
    for (const auto& handler : snapshot) {
        ++report.attempted;
        try { handler->invoke(*diagnostic); }
        catch (...) { ++report.failed; }
    }
    return report;
}

} // namespace Workers::execution
