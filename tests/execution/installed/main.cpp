#include <Workers/execution/runtime.hpp>
#include <Workers/worker/thread_pool.hpp>
using namespace Workers::execution;
struct InstalledLease final : ExecutionLease {
    bool& fail;
    explicit InstalledLease(bool& fail):fail(fail) {}
    Status start() override { return fail ? Status{ErrorCode::startup_failed, Phase::startup} : Status{}; }
    Status stop() override { return {}; }
};
struct InstalledIsolationLease final : IsolationLease {
    Status verify(const ExecutionLease&) override { return {}; }
    Status release() override { return {}; }
};
struct InstalledIsolationProvider final : IsolationProvider {
    isolation_provision_t prepare(const ContextSpec&) override {
        return std::unique_ptr<IsolationLease>(new InstalledIsolationLease);
    }
};
struct InstalledFactory final : ExecutionFactory {
    bool fail{};
    Status validate(const ContextSpec&) override { return {}; }
    lease_provision_t provision(const ContextSpec&) override {
        return std::unique_ptr<ExecutionLease>(new InstalledLease(fail));
    }
    lease_provision_t provision_with_policy(const ContextSpec& spec, const IsolationLease&) override {
        return provision(spec);
    }
};
struct InstalledTransport final : Transport {
    Status start() override { return {}; }
    Status close() override { return {}; }
};
struct InstalledTransportFactory final : TransportFactory {
    Status validate(const TransportSpec&) override { return {}; }
    transport_provision_t provision(const TransportBinding&, const TransportSpec&, const ExecutionLease&) override {
        return std::unique_ptr<Transport>(new InstalledTransport);
    }
};
struct InstalledScheduler final : Scheduler {
    worker_selection_t select(std::span<const WorkerCandidate> candidates) override {
        return candidates.back().worker;
    }
};
struct InstalledSupervisor final : SupervisorPolicy {
    recovery_decision_t decide(const StartupFailure&) override { return RecoveryDecision::retry; }
};
int main() {
    Runtime r;
    auto w=r.create_worker(WorkerPlan::local(r.root(),2));
    if (!w) return 1;
    auto s=r.snapshot(w.value());
    if (!s || s.value().state!=State::created) return 2;
    auto c=r.snapshot(s.value().context);
    if (!c || c.value().spec.lanes!=2) return 3;
    if (!r.start(w.value())) return 4;
    auto task=r.push({.worker=w.value(),.thread_type=ThreadType::pooled}, [] {return 42;});
    if (!task || !task.value().wait_until(std::chrono::steady_clock::now()+std::chrono::seconds(5))) return 16;
    auto answer=task.value().take_result();
    if (!answer || answer.value()!=42) return 17;
    const auto failure=r.push({.isolation=IsolationRequirement::required}, []{}).status();
    if (failure.code!=ErrorCode::unsupported_feature) return 18;
    auto diagnostic=failure.error();
    if (!diagnostic || diagnostic->details.code!=failure.code) return 6;
    if (r.report_error(failure).attempted!=0) return 7;
    if (!r.close()) return 5;
    InstalledFactory factory;
    InstalledScheduler scheduler;
    RuntimeOptions opts;
    opts.host_factory=borrow(factory);
    opts.process_factory=borrow(factory);
    InstalledIsolationProvider provider;
    opts.isolation_provider=borrow(provider);
    opts.scheduler=borrow(scheduler);
    opts.transport_factory=own(std::make_unique<InstalledTransportFactory>());
    InstalledSupervisor supervisor;
    opts.supervision=borrow(supervisor);
    Runtime custom(std::move(opts));
    auto a=custom.create_worker(WorkerPlan::local(custom.root()));
    auto b=custom.create_worker(WorkerPlan::local(custom.root()));
    if (!a || !b || !custom.start(a.value()) || !custom.start(b.value())) return 8;
    auto chosen=custom.try_get_worker();
    if (!chosen || chosen.value()!=b.value()) return 9;
    ContextSpec spec; spec.max_startup_retries=1;
    auto context=custom.create_context(custom.root(),spec).value();
    factory.fail=true;
    if (custom.start(context).code!=ErrorCode::startup_failed) return 11;
    factory.fail=false;
    if (!custom.recover_startup(context) || custom.snapshot(context).value().startup_retries!=1) return 12;
    auto plan=WorkerPlan::process(custom.root(), "test-child");
    plan.context.isolation=IsolationRequirement::provider_managed;
    plan.context.transport=TransportSpec{};
    auto managed=custom.create_worker(plan);
    if (!managed || !custom.start(managed.value())) return 13;
    auto snapshot=custom.snapshot(custom.snapshot(managed.value()).value().context);
    if (!snapshot || snapshot.value().isolation_evidence!=IsolationEvidence::provider_declared || !snapshot.value().transport_ready) return 14;
    if (custom.try_get_worker({.isolation=IsolationRequirement::required}).status().code!=ErrorCode::unsupported_feature) return 15;
    return custom.close()?0:10;
}
