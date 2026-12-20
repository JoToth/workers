#include <Workers/execution/runtime.hpp>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <vector>
using namespace Workers::execution;
#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " << #x << '\n'; std::abort(); } } while(false)
struct Trace {
    enum Mode { ok, reject, throws, null_value } prepare{}, provision{}, verify{}, release{}, stop{}, start{};
    std::vector<int> events;
    Runtime* runtime{}; ContextId context{};
    int destroyed{};
};
Status outcome(Trace::Mode mode, ErrorCode code) {
    if (mode == Trace::throws) throw std::runtime_error("test");
    return mode == Trace::reject ? Status{code} : Status{};
}
struct PolicyLease final : IsolationLease {
    Trace& t;
    explicit PolicyLease(Trace& t):t(t) {}
    Status verify(const ExecutionLease&) override {
        t.events.push_back(4);
        if(t.runtime) { CHECK(t.runtime->snapshot(t.context).value().state==State::starting); CHECK(t.runtime->stop(t.context).code==ErrorCode::busy); }
        return outcome(t.verify,ErrorCode::policy_verification_failed);
    }
    Status release() override { t.events.push_back(6); return outcome(t.release,ErrorCode::termination_failed); }
};
struct Provider final : IsolationProvider {
    Trace& t;
    explicit Provider(Trace& t):t(t) {}
    ~Provider() override { ++t.destroyed; }
    isolation_provision_t prepare(const ContextSpec&) override {
        t.events.push_back(1);
        auto s=outcome(t.prepare,ErrorCode::permission_denied); if(!s) return s;
        if(t.prepare==Trace::null_value) return std::unique_ptr<IsolationLease>{};
        return std::unique_ptr<IsolationLease>(new PolicyLease(t));
    }
};
struct Lease final : ExecutionLease {
    Trace& t; explicit Lease(Trace& t):t(t) {}
    Status start() override { t.events.push_back(3); return outcome(t.start,ErrorCode::startup_failed); }
    Status stop() override { t.events.push_back(5); return outcome(t.stop,ErrorCode::termination_failed); }
};
struct Factory final : ExecutionFactory {
    Trace& t; explicit Factory(Trace& t):t(t) {}
    Status validate(const ContextSpec&) override { return {}; }
    lease_provision_t provision(const ContextSpec&) override { return std::unique_ptr<ExecutionLease>(new Lease(t)); }
    lease_provision_t provision_with_policy(const ContextSpec&, const IsolationLease& policy) override {
        CHECK(dynamic_cast<const PolicyLease*>(&policy)); t.events.push_back(2);
        auto s=outcome(t.provision,ErrorCode::startup_failed); if(!s) return s;
        if(t.provision==Trace::null_value) return std::unique_ptr<ExecutionLease>{};
        return provision(ContextSpec{});
    }
};
struct LegacyFactory final : ExecutionFactory {
    Status validate(const ContextSpec&) override { return {}; }
    lease_provision_t provision(const ContextSpec&) override { std::abort(); }
};
int main() {
    Trace t; Factory f(t); RuntimeOptions o; o.process_factory=borrow(f); o.isolation_provider=own(std::make_unique<Provider>(t));
    Runtime r(std::move(o)); t.runtime=&r;
    auto plan=WorkerPlan::process(r.root(),"child"); plan.context.isolation=IsolationRequirement::provider_managed;
    auto w=r.create_worker(plan).value(); auto c=r.snapshot(w).value().context; t.context=c;
    CHECK(r.start(w)); CHECK((t.events==std::vector<int>{1,2,3,4}));
    CHECK(r.snapshot(c).value().isolation_evidence==IsolationEvidence::provider_declared);
    CHECK(r.try_get_worker({.isolation=IsolationRequirement::provider_managed}).value()==w);
    CHECK(r.try_get_worker({.isolation=IsolationRequirement::none}).status().code==ErrorCode::worker_unavailable);
    CHECK(r.try_get_worker({.isolation=IsolationRequirement::required}).status().code==ErrorCode::unsupported_feature);
    CHECK(r.try_get_worker({.isolation=static_cast<IsolationRequirement>(99)}).status().code==ErrorCode::invalid_configuration);
    t.stop=Trace::reject; CHECK(r.stop(w).code==ErrorCode::cleanup_pending); CHECK(t.events.back()==5);
    CHECK(r.snapshot(c).value().isolation_evidence==IsolationEvidence::none);
    CHECK(r.start(w).code==ErrorCode::invalid_state); CHECK(r.recover_startup(c).code==ErrorCode::invalid_state);
    t.stop=Trace::ok; t.release=Trace::reject; CHECK(r.close().code==ErrorCode::cleanup_pending); CHECK(t.destroyed==0 && t.events.back()==6);
    auto before=t.events.size(); t.release=Trace::throws; CHECK(r.close().code==ErrorCode::cleanup_pending); CHECK(t.events.size()==before+1 && t.events.back()==6);
    t.release=Trace::ok; CHECK(r.close()); CHECK(t.destroyed==1 && t.events.back()==6);
    // Fail-closed required mode cannot launch any backend, even with a provider.
    Trace u; Factory g(u); Provider p(u); RuntimeOptions b; b.process_factory=borrow(g); b.isolation_provider=borrow(p); Runtime x(std::move(b));
    auto spec=plan.context; spec.isolation=IsolationRequirement::required;
    auto req=x.create_context(x.root(),spec).value(); CHECK(x.start(req).code==ErrorCode::unsupported_feature); CHECK(u.events.empty());
    spec.placement=Placement::host; spec.executable.clear(); CHECK(x.create_context(x.root(),spec).status().code==ErrorCode::invalid_configuration);
    spec.isolation=static_cast<IsolationRequirement>(99); CHECK(x.create_context(x.root(),spec).status().code==ErrorCode::invalid_configuration);
    spec=plan.context; auto a=x.create_context(x.root(),spec).value();
    for(auto mode:{Trace::reject,Trace::throws,Trace::null_value}) {
        u.prepare=mode; u.events.clear(); CHECK(!x.start(a)); CHECK((u.events==std::vector<int>{1}));
        CHECK(x.snapshot(a).value().state==State::failed);
    }
    u.prepare=Trace::ok;
    for(auto mode:{Trace::reject,Trace::throws,Trace::null_value}) {
        u.provision=mode; u.events.clear(); CHECK(!x.start(a)); CHECK((u.events==std::vector<int>{1,2,6}));
    }
    u.provision=Trace::ok;
    for(auto mode:{Trace::reject,Trace::throws}) {
        u.start=mode; u.events.clear(); CHECK(!x.start(a)); CHECK((u.events==std::vector<int>{1,2,3,5,6}));
    }
    u.start=Trace::ok;
    for(auto mode:{Trace::reject,Trace::throws}) {
        u.verify=mode; u.events.clear(); CHECK(!x.start(a)); CHECK((u.events==std::vector<int>{1,2,3,4,5,6}));
        CHECK(x.snapshot(a).value().isolation_evidence==IsolationEvidence::none);
    }
    u.verify=Trace::reject; u.release=Trace::reject; CHECK(x.start(a).code==ErrorCode::cleanup_pending); CHECK(x.remove(a).code==ErrorCode::invalid_state);
    u.release=Trace::ok; CHECK(x.stop(a)); CHECK(x.remove(a)); CHECK(x.close());
    for(auto mode:{Selection::Default,Selection::Disabled,Selection::Owned,Selection::Borrowed}) {
        RuntimeOptions opts; LegacyFactory legacy; opts.process_factory=borrow(legacy);
        if(mode==Selection::Disabled) opts.isolation_provider=ComponentSelection<IsolationProvider>::disabled();
        if(mode==Selection::Owned) opts.isolation_provider=own(std::unique_ptr<IsolationProvider>{});
        if(mode==Selection::Borrowed) opts.isolation_provider=borrow(p);
        Runtime rt(std::move(opts)); auto id=rt.create_context(rt.root(),spec).value();
        CHECK(rt.start(id).code==(mode==Selection::Owned?ErrorCode::invalid_configuration:ErrorCode::unsupported_feature)); CHECK(rt.close());
    }
    std::cout << "Isolation provider lifecycle PASS\n";
}
