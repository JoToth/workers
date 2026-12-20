#include <Workers/Workers.hpp>
#include "cgroup_access.hpp"
#include <mutex>
#include <thread>
#if WORKERS_ENABLE_PROCESS_RUNTIME
#include "../process/body_launch.hpp"
#endif

namespace Workers {
namespace {
using execution::Runtime;
enum class ServiceState { idle, starting, ready, closing, stopped };
struct Service {
    std::mutex mutex;
    ServiceState state{ServiceState::idle};
    bool closing_active{};
    std::shared_ptr<Runtime> instance;
    // Static teardown is externally serialized by the application; tasks
    // may still finish and re-enter the gate while close drains them.
    ~Service() {
        while (!Workers::stop()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
};
// A forked body must not operate on the inherited parent service. Its own
// fresh facade remains active until its locally created workers are drained.
Service*& service_override() { static Service* value{}; return value; }
Service& service() {
    if (auto* local = service_override()) return *local;
    static Service value;
    return value;
}
Status unavailable(ServiceState state) {
    if (state == ServiceState::starting || state == ServiceState::closing) return {ErrorCode::busy};
    if (state == ServiceState::idle) return {ErrorCode::worker_unavailable};
    return {ErrorCode::invalid_state};
}
execution::ContextSpec context_options(WorkerOptions options) {
    return {.placement=options.placement, .lanes=options.lanes, .processes=options.processes,
            .max_startup_retries=options.max_startup_retries, .isolation=options.isolation,
            .transport=std::move(options.transport), .thread_type=options.thread_type,
            .max_outstanding=options.max_outstanding, .timeout=options.timeout, .affinity=std::move(options.affinity), .cgroup=std::move(options.cgroup), .strict_affinity=options.strict_affinity};
}
bool unsupported_body_placement(const WorkerOptions& options) {
    return options.placement == Placement::child || options.placement == Placement::process_group;
}
// Caller has reserved the starting state. No service lock is held during
// component calls or destruction. Failure retains any unresolved instance.
Status initialize(Service& s, WorkerOptions options, Components components,
                  execution::WorkerId* initial_id = nullptr,
                  std::shared_ptr<Runtime>* initial_owner = nullptr, bool use_as_default = false,
                  std::function<void(std::stop_token)> body = {}, bool cooperative = true, execution::WorkerSpec spec = {}) {
    std::shared_ptr<Runtime> instance;
    Status result;
    try {
        if (use_as_default) components.default_task_timeout = options.timeout.thread.task.or_else(components.default_task_timeout);
        instance = std::make_shared<Runtime>(std::move(components));
        auto worker = instance->create_worker(execution::WorkerPlan{instance->root(), context_options(std::move(options)), std::move(spec)}, std::move(body), cooperative);
        result = worker ? instance->start(worker.value()) : worker.status();
        if (result && initial_id) *initial_id = worker.value();
        if (result && initial_owner) *initial_owner = instance;
    } catch (const std::invalid_argument&) { result = {ErrorCode::invalid_configuration}; }
    catch (...) { result = {ErrorCode::component_error}; }
    std::lock_guard lock(s.mutex);
    s.instance = std::move(instance);
    s.state = result ? ServiceState::ready : (s.instance ? ServiceState::closing : ServiceState::stopped);
    return result;
}
}

Status start(WorkerOptions options, Components components) {
    if (unsupported_body_placement(options) || options.cgroup.specified()) return {ErrorCode::unsupported_feature, Phase::configuration};
    auto& s = service();
    {
        std::lock_guard lock(s.mutex);
        if (s.state != ServiceState::idle && s.state != ServiceState::stopped) return unavailable(s.state);
        s.state = ServiceState::starting;
    }
    return initialize(s, std::move(options), std::move(components), nullptr, nullptr, true);
}
Status stop() {
    auto& s = service();
    std::shared_ptr<Runtime> instance;
    {
        std::lock_guard lock(s.mutex);
        if (s.state == ServiceState::starting || s.closing_active) return {ErrorCode::busy};
        if (!s.instance) { s.state = ServiceState::stopped; return {}; }
        if (s.instance->executing_here()) return {ErrorCode::would_deadlock};
        s.state = ServiceState::closing;
        s.closing_active = true;
        instance = s.instance;
    }
    Status result;
    try { result = instance->close(); }
    catch (...) { result = {ErrorCode::component_error}; }
    {
        std::lock_guard lock(s.mutex);
        s.closing_active = false;
        if (result) { s.instance.reset(); s.state = ServiceState::stopped; }
        // Otherwise remain closing: explicit retry required, no new admission.
    }
    return result;
}
error_dispatch_t report_error(Status status) {
    auto owner = detail::access_workers(false);
    if (!owner) return owner.status();
    return owner.value()->report_error(status);
}
namespace detail {
service_access_t access_workers(bool lazy, PushOptions options) {
    WorkerOptions initial;
    auto& s = service();
    {
        std::lock_guard lock(s.mutex);
        if (s.state == ServiceState::ready) return s.instance;
        if (!lazy || s.state != ServiceState::idle) return unavailable(s.state);
        if (!options.deadline && !options.timeout.thread.task.specified() && options.timeout_action == TimeoutAction::request_stop)
            return Status{ErrorCode::invalid_configuration};
        initial.lanes = options.lanes.value_or(std::max<std::size_t>(1, options.affinity.size()));
        initial.affinity = std::move(options.affinity);
        initial.thread_type = options.thread_type.value_or(ThreadType::pooled);
        if (!initial.lanes || initial.lanes > 64 || initial.affinity.size() > initial.lanes ||
            (initial.thread_type != ThreadType::pooled && initial.thread_type != ThreadType::dedicated) ||
            (initial.thread_type == ThreadType::dedicated && initial.lanes != 1))
            return Status{ErrorCode::invalid_configuration};
        s.state = ServiceState::starting;
    }
    std::shared_ptr<Runtime> instance;
    auto result = initialize(s, std::move(initial), {}, nullptr, &instance);
    if (!result) return result;
    return instance;
}
Status check_worker_service(const std::shared_ptr<Runtime>& instance) {
    auto& s = service();
    std::lock_guard lock(s.mutex);
    if (s.instance != instance) return {ErrorCode::stale_handle};
    if (s.state != ServiceState::ready) return unavailable(s.state);
    return {};
}
} // namespace detail

detail::service_access_t WorkerHandle::lock() const {
    if (!acquisition_) return acquisition_;
    auto owner = service_.lock();
    if (!owner) return Status{ErrorCode::stale_handle};
    auto active = detail::check_worker_service(owner);
    if (!active) return active;
    auto snapshot = owner->snapshot(id_);
    if (!snapshot) return snapshot.status();
    return owner;
}
Status WorkerHandle::status() const { return lock().status(); }
Status WorkerHandle::start() const {
    auto owner = lock(); return owner ? owner.value()->start(id_) : owner.status();
}
Status WorkerHandle::stop() const {
    auto owner = lock(); return owner ? owner.value()->stop(id_) : owner.status();
}
Status WorkerHandle::remove() const {
    auto owner = lock(); return owner ? owner.value()->remove(id_) : owner.status();
}
execution::Result<AffinityReport> WorkerHandle::affinity_report() const {
    auto owner = lock();
    return owner ? (*owner)->affinity_report(id_) : execution::Result<AffinityReport>(owner.status());
}
execution::Result<std::vector<std::size_t>> WorkerHandle::requested_affinity() const {
    auto owner = lock();
    return owner ? (*owner)->requested_affinity(id_) : execution::Result<std::vector<std::size_t>>(owner.status());
}
execution::Result<std::vector<std::size_t>> WorkerHandle::effective_affinity() const {
    auto report = affinity_report();
    if (!report) return report.status();
    return std::move(report->effective);
}
execution::Result<std::optional<Status>> WorkerHandle::body_result() const {
    auto owner = lock();
    if (!owner) return owner.status();
    return owner.value()->body_result(id_);
}
#if WORKERS_ENABLE_PROCESS_RUNTIME
execution::Result<std::optional<process::ProcessExit>> WorkerHandle::process_exit() const {
    auto owner = lock();
    if (!owner) return owner.status();
    return owner.value()->process_exit(id_);
}
#endif
WorkerHandle create_worker(WorkerOptions options) {
    return detail::create_worker_impl(std::move(options), {}, false);
}
WorkerHandle detail::create_worker_impl(WorkerOptions options, std::function<void(std::stop_token)> body, bool cooperative) {
    return create_context_impl(std::move(options), std::move(body), cooperative, {});
}
WorkerHandle detail::create_context_impl(WorkerOptions options, std::function<void(std::stop_token)> body, bool cooperative, execution::WorkerSpec spec) {
    // Reject invalid cgroup/placement combinations independently of the
    // parent's ability to launch a body. This check is read-only and cannot
    // start a process. A valid child still has to pass the fork safety guard.
    if (options.cgroup.specified()) {
        auto status = execution::detail::CgroupAccess::validate_target(options.cgroup, options.placement);
        if (!status) return WorkerHandle(status);
    }
    bool child_body = false;
#if WORKERS_ENABLE_PROCESS_RUNTIME
    child_body = (options.placement == Placement::child || options.placement == Placement::process_group) && body && !cooperative;
    if (child_body && !process::detail::single_threaded_body_parent())
        return WorkerHandle(Status{ErrorCode::unsupported_feature, Phase::configuration});
#endif
    if (options.cgroup.specified() && options.isolation == IsolationRequirement::none)
        options.isolation = IsolationRequirement::required;
    if (options.cgroup.specified() && ((!child_body && options.placement != Placement::host) || options.isolation != IsolationRequirement::required))
        return WorkerHandle(Status{ErrorCode::unsupported_feature, Phase::configuration});
    if ((!child_body && unsupported_body_placement(options)) ||
        (body && ((!child_body && options.placement != Placement::host) || options.lanes != 1 ||
        (options.isolation != IsolationRequirement::none && !options.cgroup.specified()) || options.transport || options.timeout.thread.task.specified())))
        return WorkerHandle(Status{ErrorCode::unsupported_feature, Phase::configuration});
    if (child_body) {
        body = [body = std::move(body)](std::stop_token token) {
            auto*& slot = service_override();
            struct Restore { Service*& slot; Service* previous; ~Restore() { slot = previous; } } restore{slot, slot};
            Service child;
            slot = &child;
            body(token);
        };
    }
    auto& s = service();
    bool first{};
    {
        std::lock_guard lock(s.mutex);
        if (s.state == ServiceState::idle) {
            s.state = ServiceState::starting;
            first = true;
        }
    }
    // The first explicit creation provisions only the requested context,
    // not an unrelated default pool as a side effect.
    if (first) {
        execution::WorkerId id;
        std::shared_ptr<Runtime> instance;
        auto result = initialize(s, std::move(options), {}, &id, &instance, false, std::move(body), cooperative, std::move(spec));
        if (!result) return WorkerHandle(result);
        return WorkerHandle(instance, id);
    }
    auto owner = detail::access_workers(false);
    if (!owner) return WorkerHandle(owner.status());
    auto& runtime = *owner.value();
    auto worker = runtime.create_worker(execution::WorkerPlan{runtime.root(), context_options(std::move(options)), std::move(spec)}, std::move(body), cooperative);
    if (!worker) return WorkerHandle(worker.status());
    auto started = runtime.start(worker.value());
    if (!started) {
        // Unresolved resources remain owned by the service until stop succeeds.
        (void)runtime.remove(worker.value());
        return WorkerHandle(started);
    }
    return WorkerHandle(owner.value(), worker.value());
}
namespace {
WorkerOptions thread_options(ThreadOptions options) {
    return {.thread_type=ThreadType::dedicated, .affinity=std::move(options.affinity), .strict_affinity=options.strict_affinity, .cgroup=std::move(options.cgroup)};
}
}
ThreadHandle detail::create_thread_impl(ThreadOptions options, std::function<void(std::stop_token)> body, bool cooperative) {
    return ThreadHandle(create_context_impl(thread_options(std::move(options)), std::move(body), cooperative, {.standalone_thread=true}));
}
PoolHandle create_pool(WorkerOptions options) {
    if (options.affinity.size() > options.lanes)
        return PoolHandle(WorkerHandle(Status{ErrorCode::invalid_configuration, Phase::configuration}));
    if (options.placement != Placement::host) {
        // Use the existing configuration rejection path without starting a service.
        options.placement = Placement::child;
    }
    return PoolHandle(create_worker(std::move(options)));
}
ThreadHandle PoolHandle::create_thread_impl(ThreadOptions options, std::function<void(std::stop_token)> body, bool cooperative) const {
    auto owner = handle_.lock();
    if (!owner) return ThreadHandle(WorkerHandle(owner.status()));
    // Use the same pinned service generation; never create a child in a
    // replacement generation if the parent is concurrently retired.
    auto& runtime = *owner.value();
    auto thread = runtime.create_worker({runtime.root(), context_options(thread_options(std::move(options))), {.standalone_thread=true,.owner_pool=handle_.id_}}, std::move(body), cooperative);
    if (!thread) return ThreadHandle(WorkerHandle(thread.status()));
    auto status = runtime.start(*thread);
    if (!status) { (void)runtime.remove(*thread); return ThreadHandle(WorkerHandle(status)); }
    return ThreadHandle(WorkerHandle(owner.value(), *thread));
}
Status PoolHandle::add(const ThreadHandle& thread, HandledThreadOptions options) const {
    auto owner = handle_.lock(); if (!owner) return owner.status();
    auto other = thread.handle_.lock(); if (!other) return other.status();
    if (*owner != *other) return {ErrorCode::stale_handle};
    return (*owner)->supervise_thread(handle_.id_, thread.handle_.id_, options.stop_with_pool);
}
Status PoolHandle::remove(const ThreadHandle& thread) const {
    auto owner = handle_.lock(); if (!owner) return owner.status();
    auto other = thread.handle_.lock(); if (!other) return other.status();
    if (*owner != *other) return {ErrorCode::stale_handle};
    return (*owner)->detach_thread(handle_.id_, thread.handle_.id_);
}
execution::Result<ThreadCounts> PoolHandle::thread_counts() const {
    auto owner = handle_.lock(); if (!owner) return owner.status();
    return (*owner)->thread_counts(handle_.id_);
}
WorkerHandle try_get_worker(WorkerSelectionOptions options) {
    auto owner = detail::access_workers(false);
    if (!owner) return WorkerHandle(owner.status());
    execution::WorkerSelectionOptions filter;
    filter.placement=options.placement; filter.lanes=options.lanes;
    filter.thread_type=options.thread_type; filter.isolation=options.isolation;
    filter.affinity=std::move(options.affinity);
    auto worker = owner.value()->try_get_worker(std::move(filter));
    if (!worker) return WorkerHandle(worker.status());
    return WorkerHandle(owner.value(), worker.value());
}
} // namespace Workers
