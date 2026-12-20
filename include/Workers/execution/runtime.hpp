#pragma once
#include <Workers/export.hpp>
#include <Workers/execution/components.hpp>
#include <Workers/execution/request.hpp>
#include <concepts>
#include <functional>
#if WORKERS_ENABLE_PROCESS_RUNTIME
#include <Workers/process/process_worker.hpp>
#endif

namespace Workers::execution {

struct RuntimeOptions {
    ComponentSelection<ExecutionFactory> host_factory, process_factory, custom_factory;
    std::size_t max_depth{8}, max_children{64}, max_domains{256}, max_contexts{256}, max_workers_per_context{64}, max_processes{64};
    // Null means no reporting. Separate lists isolate separate Runtimes.
    std::shared_ptr<syerror::DelegateList> error_handlers;
    ComponentSelection<Scheduler> scheduler;
    ComponentSelection<SupervisorPolicy> supervision;
    ComponentSelection<IsolationProvider> isolation_provider;
    ComponentSelection<TransportFactory> transport_factory;
    Workers::timeout default_task_timeout{ThreadTimeoutOptions::default_task};
};

// Default host factory uses the built-in ThreadPool; the optional process
// runtime provides ordinary single-process execution. Custom defaults are unavailable.
// Graph edits and close require an exclusive claim; context transitions may
// overlap on different contexts. Conflicting operations return busy.
class WORKERS_API Runtime final {
public:
    explicit Runtime(RuntimeOptions options = {});
    ~Runtime() noexcept;
    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;
    [[nodiscard]] DomainId root() const noexcept;
    [[nodiscard]] timeout_result_t task_timeout(std::optional<WorkerId> worker = {}) const;
    [[nodiscard]] domain_result_t create_domain(DomainId parent, DomainSpec spec = {});
    [[nodiscard]] context_result_t create_context(DomainId domain, ContextSpec spec = {});
    [[nodiscard]] worker_result_t create_worker(ContextId context, WorkerSpec spec = {});
    [[nodiscard]] worker_result_t create_worker(WorkerPlan plan);
    // Normalized internal body. cooperative describes actual token use;
    // child placement requires false and the documented single-threaded
    // parent construction contract. Do not reuse inherited Runtime objects.
    [[nodiscard]] worker_result_t create_worker(WorkerPlan plan, std::function<void(std::stop_token)> body, bool cooperative = true);
    [[nodiscard]] Result<std::optional<Status>> body_result(WorkerId) const;
    [[nodiscard]] Result<AffinityReport> affinity_report(WorkerId) const;
    [[nodiscard]] Result<std::vector<std::size_t>> requested_affinity(WorkerId) const;
    [[nodiscard]] domain_snapshot_t snapshot(DomainId) const;
    [[nodiscard]] context_snapshot_t snapshot(ContextId) const;
    [[nodiscard]] worker_snapshot_t snapshot(WorkerId) const;
#if WORKERS_ENABLE_PROCESS_RUNTIME
    // No value while the owned program has not exited. Retained after stop,
    // until the next start or removal. Custom leases need not support this.
    [[nodiscard]] Result<std::optional<process::ProcessExit>> process_exit(WorkerId) const;
#endif
    // Existing ready worker only; identity lookup is not a capacity reservation.
    // Custom scheduler receives eligible candidates outside internal mutexes.
    // Default selects in identity order; disabled rejects selection.
    [[nodiscard]] worker_result_t try_get_worker(WorkerSelectionOptions options = {}) const;
    // Existing ready local worker only. Options precede the callable. No
    // implicit creation or transfer of C++ code to a different process.
    template<detail::LocalCallable F>
    [[nodiscard]] auto push(F&& task) {
        return push(PushOptions{}, std::forward<F>(task));
    }
    template<detail::LocalCallable F>
    [[nodiscard]] auto push(PushOptions options, F&& task)
        -> request_result_t<std::remove_cv_t<detail::callable_result_t<F>>> {
        using T = std::remove_cv_t<detail::callable_result_t<F>>;
        constexpr bool cooperative = detail::CallableTraits<F>::cooperative;
        if (!options.deadline && !options.timeout) {
            auto budget = task_timeout(options.worker);
            if (!budget) return budget.status();
            options.timeout = budget->duration_value();
        }
        auto timing = detail::normalize_deadline(options, cooperative);
        if (!timing) return timing;
        auto completion = std::make_shared<detail::TaskCompletion<T>>(cooperative, options.deadline, options.timeout_action);
        auto future = completion->future();
        std::weak_ptr<detail::TaskCompletion<T>> observer = completion;
        std::packaged_task<void()> erased([fn = std::decay_t<F>(std::forward<F>(task)),
                                           completion = std::move(completion)]() mutable {
            if (!completion->begin()) return;
            try {
                auto invoke = [&]() -> T {
                    if constexpr (cooperative) return std::invoke(fn, completion->token());
                    else return std::invoke(fn);
                };
                if constexpr (std::is_void_v<T>) { invoke(); completion->finish(Status{}); }
                else completion->finish(Result<T>::from_value(invoke()));
            } catch (...) { completion->finish(Status{ErrorCode::task_failed}); }
        });
        std::function<void()> expire;
        if (options.deadline) expire = [observer] { if (auto state = observer.lock()) state->expire(); };
        auto admitted = push_local(std::move(options), std::move(erased), std::move(expire));
        if (!admitted) return admitted.status();
        return Request<T>(admitted.value(), std::move(future), std::move(observer));
    }
    [[nodiscard]] Status start(ContextId);
    [[nodiscard]] Status start(WorkerId);
    // One explicitly requested, budgeted retry after a confirmed startup failure.
    // No implicit retry, no automatic worker revival, no crash supervision yet.
    [[nodiscard]] Status recover_startup(ContextId);
    [[nodiscard]] Status supervise_thread(WorkerId pool, WorkerId thread, bool stop_with_pool);
    [[nodiscard]] Status detach_thread(WorkerId pool, WorkerId thread);
    [[nodiscard]] Result<ThreadCounts> thread_counts(WorkerId pool) const;
    [[nodiscard]] Status stop(ContextId);
    [[nodiscard]] Status stop(WorkerId);
    [[nodiscard]] Status remove(DomainId);
    [[nodiscard]] Status remove(ContextId);
    [[nodiscard]] Status remove(WorkerId);
    [[nodiscard]] Status close();
    // Used by lifecycle owners to reject synchronous self-shutdown.
    [[nodiscard]] bool executing_here() const noexcept;
    // Explicit reporting: no implicit observer calls on lifecycle paths.
    // No Runtime locks are taken. Callbacks may run concurrently and throw;
    // per-delegate exceptions are counted, preparation failures propagate.
    [[nodiscard]] ErrorDispatchReport report_error(Status) const;
private:
    [[nodiscard]] request_id_result_t push_local(PushOptions, std::packaged_task<void()>, std::function<void()> expire);
    [[nodiscard]] worker_result_t select_worker(WorkerSelectionOptions, bool local_only, std::uint64_t* incarnation = nullptr) const;
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace Workers::execution
