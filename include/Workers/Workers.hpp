#pragma once
#include <Workers/execution/runtime.hpp>
#include <tuple>
#include <Workers/worker/thread_pool.hpp>
#include <Workers/runtime/supervisor.hpp>
#if defined(WORKERS_ENABLE_PROCESS_RUNTIME) && WORKERS_ENABLE_PROCESS_RUNTIME
#include <Workers/process/process_worker.hpp>
#include <Workers/process/process_pool.hpp>
#include <Workers/runtime/linux_isolation.hpp>
#endif

namespace Workers {
using execution::Status;
using execution::ErrorCode;
using execution::Phase;
using execution::State;
using execution::Placement;
using execution::ThreadType;
using execution::TimeoutAction;
using execution::IsolationRequirement;
using execution::CgroupOptions;
using execution::CgroupMode;
using execution::CgroupHandle;
using execution::open_cgroup;
using execution::CgroupCreateOptions;
using execution::create_cgroup;
using execution::Request;
using execution::own;
using execution::borrow;
using execution::ExecutionFactory;
using execution::ExecutionLease;
using execution::LocalExecutionLease;
using execution::lease_provision_t;
using execution::IsolationProvider;
using execution::IsolationLease;
using execution::isolation_provision_t;
using execution::Scheduler;
using execution::WorkerCandidate;
using execution::worker_selection_t;
using execution::SupervisorPolicy;
using execution::StartupFailure;
using execution::RecoveryDecision;
using execution::recovery_decision_t;
using execution::Transport;
using execution::TransportFactory;
using execution::TransportSpec;
using execution::TransportBinding;
using execution::transport_provision_t;
using execution::ErrorDispatchReport;
using error_dispatch_t = execution::Result<ErrorDispatchReport>;
using ThreadPool = Worker::ThreadPool;
using ThreadPoolOptions = Worker::ThreadPoolOptions;
using Supervisor = runtime::Supervisor;
#if defined(WORKERS_ENABLE_PROCESS_RUNTIME) && WORKERS_ENABLE_PROCESS_RUNTIME
using ProcessWorker = process::ProcessWorker;
using ProcessPool = process::ProcessPool;
using ProcessSpec = process::ProcessSpec;
using Isolation = runtime::LinuxIsolation;
using IsolationPolicy = runtime::IsolationPolicy;
using IsolationLaunchStatus = runtime::LaunchStatus;
using IsolationRestriction = runtime::IsolationRequirement;
using FdMapping = runtime::FdMapping;
using LaunchOptions = runtime::LaunchOptions;
#endif
// Facade options describe execution, not a program image.
struct WorkerOptions {
    Placement placement{Placement::host};
    std::size_t lanes{1};
    std::size_t processes{1};
    std::size_t max_startup_retries{};
    IsolationRequirement isolation{IsolationRequirement::none};
    std::optional<TransportSpec> transport;
    ThreadType thread_type{ThreadType::pooled};
    std::size_t max_outstanding{64};
    TimeoutOptions timeout;
    std::vector<std::size_t> affinity;
    bool strict_affinity{false};
    CgroupHandle cgroup;
};
using Components = execution::RuntimeOptions;
struct ThreadOptions {
    std::vector<std::size_t> affinity;
    bool strict_affinity{false};
    CgroupHandle cgroup;
};
struct HandledThreadOptions { bool stop_with_pool{false}; };
using ThreadCounts = execution::ThreadCounts;
using execution::AffinityReport;
using execution::AffinityWarning;
using execution::AffinityDiagnostic;

// Constraints for selecting an existing worker; no internal identity required.
struct PushOptions {
    std::optional<Placement> placement;
    std::optional<std::size_t> lanes;
    std::optional<ThreadType> thread_type;
    std::optional<IsolationRequirement> isolation;
    std::optional<std::chrono::steady_clock::time_point> deadline;
    TimeoutOptions timeout;
    TimeoutAction timeout_action{TimeoutAction::keep_running};
    Priority priority{Priority::normal};
    std::optional<std::uint64_t> routing_key;
    bool strict_routing{true};
    std::vector<std::size_t> affinity;
};
struct WorkerSelectionOptions {
    std::optional<Placement> placement;
    std::optional<std::size_t> lanes;
    std::optional<ThreadType> thread_type;
    std::optional<IsolationRequirement> isolation;
    std::vector<std::size_t> affinity;
};

class WorkerHandle;
class ThreadHandle;
class PoolHandle;
namespace detail {
WORKERS_API WorkerHandle create_worker_impl(WorkerOptions, std::function<void(std::stop_token)>, bool cooperative);
WORKERS_API WorkerHandle create_context_impl(WorkerOptions, std::function<void(std::stop_token)>, bool, execution::WorkerSpec);
WORKERS_API ThreadHandle create_thread_impl(ThreadOptions, std::function<void(std::stop_token)>, bool);
using service_access_t = execution::Result<std::shared_ptr<execution::Runtime>>;
WORKERS_API service_access_t access_workers(bool lazy, PushOptions options = {});
WORKERS_API Status check_worker_service(const std::shared_ptr<execution::Runtime>&);
inline execution::PushOptions push_options(PushOptions options) {
    execution::PushOptions out;
    out.placement=options.placement; out.lanes=options.lanes;
    out.thread_type=options.thread_type; out.isolation=options.isolation;
    out.deadline=options.deadline; out.timeout=options.timeout.thread.task.duration_value(); out.timeout_action=options.timeout_action;
    out.priority=options.priority; out.routing_key=options.routing_key;
    out.strict_routing=options.strict_routing; out.affinity=std::move(options.affinity);
    return out;
}
// Process and transport limits are not callable submission options. Reject
// them instead of pretending an unused setting is enforced.
inline Status validate_timing_options(const PushOptions& options) {
    if (options.timeout.process.specified() || options.timeout.transport.specified())
        return {ErrorCode::unsupported_feature};
    if (!valid_priority(options.priority) || !valid_affinity(options.affinity) ||
        !options.timeout.thread.task.valid() ||
        (options.timeout_action != TimeoutAction::keep_running && options.timeout_action != TimeoutAction::request_stop))
        return {ErrorCode::invalid_configuration};
    return {};
}
template<class F> concept Callable = execution::detail::LocalCallable<F>;
// Stored application arguments are reusable lvalues. std::ref/std::cref opt
// into reference semantics; a restart never implicitly consumes an argument.
template<class F, class... A>
concept PlainBody = requires(std::decay_t<F>& fn, std::unwrap_ref_decay_t<A>&... args) {
    { std::invoke(fn, args...) } -> std::same_as<void>;
};
template<class F, class... A>
concept TokenBody = !std::invocable<std::decay_t<F>&, std::unwrap_ref_decay_t<A>&...> &&
    requires(std::decay_t<F>& fn, std::unwrap_ref_decay_t<A>&... args) {
        { std::invoke(fn, std::stop_token{}, args...) } -> std::same_as<void>;
    };
template<class F, class... A>
concept WorkerBody = std::is_constructible_v<std::decay_t<F>, F> &&
    (std::is_constructible_v<std::unwrap_ref_decay_t<A>, A> && ...) &&
    (PlainBody<F, A...> || TokenBody<F, A...>);
template<class F> using callable_request_t = Request<std::remove_cv_t<execution::detail::callable_result_t<F>>>;
template<Callable F> auto dispatch(execution::Runtime& service, execution::PushOptions options, F&& task)
    -> callable_request_t<F> {
    auto result = service.push(std::move(options), std::forward<F>(task));
    if (!result) return callable_request_t<F>::rejected(result.status());
    return std::move(result).value();
}
} // namespace detail

// Optional explicit configuration before use. A successful stop drains the
// default service; only explicit start can open a new generation afterwards.
[[nodiscard]] WORKERS_API Status start(WorkerOptions options = {}, Components components = {});
[[nodiscard]] WORKERS_API Status stop();
[[nodiscard]] WORKERS_API error_dispatch_t report_error(Status status);

// A non-owning, generation-bound logical worker. Copying it does not extend
// the service lifetime. Dropping the handle does not stop or remove the worker.
class WORKERS_API WorkerHandle {
public:
    [[nodiscard]] Status status() const;
    [[nodiscard]] explicit operator bool() const { return bool(status()); }
    [[nodiscard]] auto error() const { return status().error(); }
    [[nodiscard]] Status start() const;
    [[nodiscard]] Status stop() const;
    [[nodiscard]] Status remove() const;
    [[nodiscard]] execution::Result<AffinityReport> affinity_report() const;
    [[nodiscard]] execution::Result<std::vector<std::size_t>> requested_affinity() const;
    [[nodiscard]] execution::Result<std::vector<std::size_t>> effective_affinity() const;
    [[nodiscard]] execution::Result<std::optional<Status>> body_result() const;
#if WORKERS_ENABLE_PROCESS_RUNTIME
    [[nodiscard]] execution::Result<std::optional<process::ProcessExit>> process_exit() const;
#endif
    template<detail::Callable F> [[nodiscard]] auto push(F&& task) const {
        return push(PushOptions{}, std::forward<F>(task));
    }
    template<detail::Callable F> [[nodiscard]] auto push(PushOptions options, F&& task) const
        -> detail::callable_request_t<F> {
        using ticket_t = detail::callable_request_t<F>;
        constexpr bool cooperative = execution::detail::CallableTraits<F>::cooperative;
        const auto started = std::chrono::steady_clock::now();
        if (auto status = detail::validate_timing_options(options); !status) return ticket_t::rejected(status);
        auto spec = detail::push_options(options);
        const bool explicit_timing = spec.deadline || spec.timeout;
        if (explicit_timing) {
            if (auto timing = execution::detail::normalize_deadline(spec, cooperative, started); !timing) return ticket_t::rejected(timing);
        }
        auto service = lock();
        if (!service) return ticket_t::rejected(service.status());
        if (!explicit_timing) {
            auto budget = service.value()->task_timeout(id_);
            if (!budget) return ticket_t::rejected(budget.status());
            spec.timeout = budget->duration_value();
            if (auto timing = execution::detail::normalize_deadline(spec, cooperative, started); !timing) return ticket_t::rejected(timing);
        }
        spec.worker = id_;
        return detail::dispatch(*service.value(), std::move(spec), std::forward<F>(task));
    }
private:
    friend WorkerHandle detail::create_worker_impl(WorkerOptions, std::function<void(std::stop_token)>, bool);
    friend WorkerHandle detail::create_context_impl(WorkerOptions, std::function<void(std::stop_token)>, bool, execution::WorkerSpec);
    friend class PoolHandle;
    friend PoolHandle create_pool(WorkerOptions);
    friend WorkerHandle try_get_worker(WorkerSelectionOptions);
    explicit WorkerHandle(Status status) : acquisition_(status) {}
    WorkerHandle(const std::shared_ptr<execution::Runtime>& service, execution::WorkerId id)
        : service_(service), id_(id) {}
    [[nodiscard]] detail::service_access_t lock() const;
    std::weak_ptr<execution::Runtime> service_;
    execution::WorkerId id_;
    Status acquisition_{};
};

// Create and start a worker. Explicit options describe its execution context.
[[nodiscard]] WORKERS_API WorkerHandle create_worker(WorkerOptions options = {});
// Reusable application arguments, with explicit reference semantics.
namespace detail {
template<class F, class... A> requires WorkerBody<F, A...>
std::function<void(std::stop_token)> bind_body(F&& body, A&&... args) {
    constexpr bool cooperative = TokenBody<F, A...>;
    using Bound = std::tuple<std::decay_t<F>, std::unwrap_ref_decay_t<A>...>;
    auto bound = std::make_shared<Bound>(std::forward<F>(body), std::forward<A>(args)...);
    return [bound = std::move(bound)](std::stop_token token) {
        std::apply([&](auto& fn, auto&... values) {
            if constexpr (cooperative) std::invoke(fn, std::move(token), values...);
            else std::invoke(fn, values...);
        }, *bound);
    };
}
}
// Compatibility entry point for the pre-release body API (including process
// bodies). New host application code should use create_thread.
template<class F, class... A> requires detail::WorkerBody<F, A...>
[[nodiscard]] WorkerHandle create_worker(WorkerOptions options, F&& body, A&&... args) {
    return detail::create_worker_impl(std::move(options), detail::bind_body(std::forward<F>(body), std::forward<A>(args)...), detail::TokenBody<F, A...>);
}
class WORKERS_API ThreadHandle {
public:
    [[nodiscard]] Status status() const { return handle_.status(); }
    [[nodiscard]] explicit operator bool() const { return bool(status()); }
    [[nodiscard]] auto error() const { return status().error(); }
    [[nodiscard]] Status start() const { return handle_.start(); }
    [[nodiscard]] Status stop() const { return handle_.stop(); }
    [[nodiscard]] Status remove() const { return handle_.remove(); }
    [[nodiscard]] auto affinity_report() const { return handle_.affinity_report(); }
    [[nodiscard]] auto requested_affinity() const { return handle_.requested_affinity(); }
    [[nodiscard]] auto effective_affinity() const { return handle_.effective_affinity(); }
    [[nodiscard]] execution::Result<std::optional<Status>> body_result() const { return handle_.body_result(); }
private:
    friend class PoolHandle;
    friend ThreadHandle detail::create_thread_impl(ThreadOptions, std::function<void(std::stop_token)>, bool);
    explicit ThreadHandle(WorkerHandle handle) : handle_(std::move(handle)) {}
    WorkerHandle handle_;
};
template<class F, class... A> requires detail::WorkerBody<F, A...>
[[nodiscard]] ThreadHandle create_thread(ThreadOptions options, F&& body, A&&... args) {
    return detail::create_thread_impl(std::move(options), detail::bind_body(std::forward<F>(body), std::forward<A>(args)...), detail::TokenBody<F, A...>);
}
// Explicit host pool; lanes count task workers only. Owned application
// threads have their own native thread, not a lane from the task scheduler.
class WORKERS_API PoolHandle {
public:
    [[nodiscard]] Status status() const { return handle_.status(); }
    [[nodiscard]] explicit operator bool() const { return bool(status()); }
    [[nodiscard]] auto error() const { return status().error(); }
    [[nodiscard]] Status start() const { return handle_.start(); }
    [[nodiscard]] Status stop() const { return handle_.stop(); }
    [[nodiscard]] Status remove() const { auto stopped = stop(); return stopped ? handle_.remove() : stopped; }
    [[nodiscard]] auto affinity_report() const { return handle_.affinity_report(); }
    [[nodiscard]] auto requested_affinity() const { return handle_.requested_affinity(); }
    [[nodiscard]] auto effective_affinity() const { return handle_.effective_affinity(); }
    template<detail::Callable F> [[nodiscard]] auto push(F&& task) const { return handle_.push(std::forward<F>(task)); }
    template<detail::Callable F> [[nodiscard]] auto push(PushOptions options, F&& task) const { return handle_.push(std::move(options), std::forward<F>(task)); }
    template<class F, class... A> requires detail::WorkerBody<F, A...>
    [[nodiscard]] ThreadHandle create_thread(ThreadOptions options, F&& body, A&&... args) const {
        return create_thread_impl(std::move(options), detail::bind_body(std::forward<F>(body), std::forward<A>(args)...), detail::TokenBody<F, A...>);
    }
    [[nodiscard]] Status add(const ThreadHandle&, HandledThreadOptions = {}) const;
    [[nodiscard]] Status remove(const ThreadHandle&) const;
    [[nodiscard]] execution::Result<ThreadCounts> thread_counts() const;
    [[nodiscard]] execution::Result<std::size_t> owned_threads() const {
        auto counts = thread_counts();
        if (!counts) return counts.status();
        return counts->owned;
    }
    [[nodiscard]] execution::Result<std::size_t> handled_threads() const {
        auto counts = thread_counts();
        if (!counts) return counts.status();
        return counts->handled;
    }
private:
    friend PoolHandle create_pool(WorkerOptions);
    explicit PoolHandle(WorkerHandle handle) : handle_(std::move(handle)) {}
    [[nodiscard]] ThreadHandle create_thread_impl(ThreadOptions, std::function<void(std::stop_token)>, bool) const;
    WorkerHandle handle_;
};
[[nodiscard]] WORKERS_API PoolHandle create_pool(WorkerOptions options = {});
// Existing-only; never creates a worker or waits for startup.
[[nodiscard]] WORKERS_API WorkerHandle try_get_worker(WorkerSelectionOptions options = {});

template<detail::Callable F> [[nodiscard]] auto push(PushOptions options, F&& task)
    -> detail::callable_request_t<F> {
    using ticket_t = detail::callable_request_t<F>;
    // Reject unsupported callable placement before any lazy initialization.
    if ((options.placement && *options.placement != Placement::host) ||
        (options.isolation && *options.isolation != IsolationRequirement::none))
        return ticket_t::rejected({ErrorCode::unsupported_feature});
    constexpr bool cooperative = execution::detail::CallableTraits<F>::cooperative;
    const auto started = std::chrono::steady_clock::now();
    if (auto status = detail::validate_timing_options(options); !status) return ticket_t::rejected(status);
    auto spec = detail::push_options(options);
    const bool explicit_timing = spec.deadline || spec.timeout;
    if (explicit_timing) {
        if (auto timing = execution::detail::normalize_deadline(spec, cooperative, started); !timing) return ticket_t::rejected(timing);
    }
    auto service = detail::access_workers(true, options);
    if (!service) return ticket_t::rejected(service.status());
    if (!explicit_timing) {
        auto budget = service.value()->task_timeout();
        if (!budget) return ticket_t::rejected(budget.status());
        spec.timeout = budget->duration_value();
        if (auto timing = execution::detail::normalize_deadline(spec, cooperative, started); !timing) return ticket_t::rejected(timing);
    }
    return detail::dispatch(*service.value(), std::move(spec), std::forward<F>(task));
}
template<detail::Callable F> [[nodiscard]] auto push(F&& task) {
    return push(PushOptions{}, std::forward<F>(task));
}
} // namespace Workers
