#include <Workers/execution/runtime.hpp>
#include "../../src/execution/identity_sequence.hpp"
#include <cstdlib>
#include <future>
#include <latch>
#include <limits>
#include <iostream>
#include <stdexcept>
#include <type_traits>
using namespace Workers::execution;
#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " << #x << '\n'; std::exit(1); } } while (false)
struct Trace { int provision{}, start{}, stop{}, destroyed{}, factories{}; bool fail_start{}, fail_stop{}, null_lease{}, reject_factory{}, throw_factory{}, throw_start{}, throw_stop{}, unsupported{}; std::latch* entered{}; std::latch* release{}; Runtime* runtime{}; ContextId context; };
struct Lease final : ExecutionLease {
    Trace& t;
    explicit Lease(Trace& t):t(t) {}
    ~Lease() override { ++t.destroyed; }
    Status start() override { ++t.start; if(t.entered) { t.entered->count_down(); t.release->wait(); } if(t.runtime) { CHECK(t.runtime->snapshot(t.context).value().state==State::starting); CHECK(t.runtime->stop(t.context).code==ErrorCode::busy); } if(t.throw_start) throw std::runtime_error("start"); return t.fail_start ? Status{ErrorCode::startup_failed} : Status{}; }
    Status stop() override { ++t.stop; if(t.throw_stop) throw std::runtime_error("stop"); return t.fail_stop ? Status{ErrorCode::termination_failed} : Status{}; }
};
struct Factory final : ExecutionFactory {
    Trace& t;
    explicit Factory(Trace& t):t(t) {}
    ~Factory() override { ++t.factories; }
    Status validate(const ContextSpec&) override { return t.unsupported ? Status{ErrorCode::unsupported_feature} : Status{}; }
    Result<std::unique_ptr<ExecutionLease>> provision(const ContextSpec&) override { ++t.provision; if(t.throw_factory) throw std::runtime_error("factory"); if(t.reject_factory) return Status{ErrorCode::resource_exhausted}; if(t.null_lease) return std::unique_ptr<ExecutionLease>{}; return std::unique_ptr<ExecutionLease>(new Lease(t)); }
};
// Public aliases are the existing result types, not new wrappers.
static_assert(std::is_same_v<domain_result_t, Result<DomainId>>);
static_assert(std::is_same_v<context_result_t, Result<ContextId>>);
static_assert(std::is_same_v<worker_result_t, Result<WorkerId>>);
static_assert(std::is_same_v<domain_snapshot_t, Result<DomainSnapshot>>);
static_assert(std::is_same_v<context_snapshot_t, Result<ContextSnapshot>>);
static_assert(std::is_same_v<worker_snapshot_t, Result<WorkerSnapshot>>);
static_assert(std::is_same_v<lease_provision_t, Result<std::unique_ptr<ExecutionLease>>>);
static_assert(std::is_same_v<worker_selection_t, Result<WorkerId>>);
static_assert(std::is_same_v<recovery_decision_t, Result<RecoveryDecision>>);
static_assert(std::is_same_v<decltype(&ExecutionFactory::provision), lease_provision_t (ExecutionFactory::*)(const ContextSpec&)>);
static_assert(std::is_same_v<decltype(&Scheduler::select), worker_selection_t (Scheduler::*)(std::span<const WorkerCandidate>)>);
static_assert(std::is_same_v<decltype(&SupervisorPolicy::decide), recovery_decision_t (SupervisorPolicy::*)(const StartupFailure&)>);
static_assert(std::is_same_v<decltype(&Runtime::create_domain), domain_result_t (Runtime::*)(DomainId, DomainSpec)>);
static_assert(std::is_same_v<decltype(&Runtime::create_context), context_result_t (Runtime::*)(DomainId, ContextSpec)>);
static_assert(std::is_same_v<decltype(&Runtime::try_get_worker), worker_result_t (Runtime::*)(WorkerSelectionOptions) const>);
static_assert(std::is_same_v<decltype(std::declval<Runtime&>().create_worker(ContextId{})), worker_result_t>);
static_assert(std::is_same_v<decltype(std::declval<Runtime&>().create_worker(WorkerPlan{})), worker_result_t>);
static_assert(std::is_same_v<decltype(std::declval<const Runtime&>().snapshot(DomainId{})), domain_snapshot_t>);
static_assert(std::is_same_v<decltype(std::declval<const Runtime&>().snapshot(ContextId{})), context_snapshot_t>);
static_assert(std::is_same_v<decltype(std::declval<const Runtime&>().snapshot(WorkerId{})), worker_snapshot_t>);
int main() {
    static_assert(!std::is_convertible_v<ContextId, WorkerId>);
    static_assert(!std::is_copy_constructible_v<Runtime>);
    static_assert(!std::is_copy_constructible_v<ComponentSelection<ExecutionFactory>>);
    RuntimeOptions no_host; no_host.host_factory = ComponentSelection<ExecutionFactory>::disabled();
    Runtime a(std::move(no_host)), b;
    CHECK(a.root()!=b.root());
    CHECK(a.create_domain(b.root()).status().code==ErrorCode::stale_handle);
    auto d=a.create_domain(a.root()).value();
    auto c=a.create_context(d, {}).value();
    auto w=a.create_worker(c).value();
    CHECK(a.snapshot(w).value().state==State::created);
    CHECK(a.start(w).code==ErrorCode::unsupported_feature);
    CHECK(a.snapshot(c).value().state==State::failed);
    CHECK(a.stop(c)); CHECK(a.remove(w)); CHECK(a.remove(c)); CHECK(a.remove(d));
    CHECK(a.snapshot(w).status().code==ErrorCode::stale_handle);
    CHECK(a.close()); CHECK(a.close()); CHECK(a.create_domain(a.root()).status().code==ErrorCode::invalid_state);
    { auto plan=WorkerPlan::local(b.root()); plan.worker.standalone_thread=true;
      CHECK(b.create_worker(plan).status().code==ErrorCode::invalid_configuration); }
    { Trace trace; Factory factory(trace); RuntimeOptions opts; opts.host_factory=borrow(factory);
      Runtime custom(std::move(opts)); auto worker=custom.create_worker(WorkerPlan::local(custom.root()),[](std::stop_token){});
      CHECK(worker); CHECK(custom.start(*worker).code==ErrorCode::unsupported_feature); CHECK(trace.provision==0);
      CHECK(custom.close()); }
    Trace t; Factory f(t); RuntimeOptions options; options.host_factory=borrow(f);
    {
        Runtime r(std::move(options)); auto ctx=r.create_context(r.root(), {}).value();
        t.runtime=&r; t.context=ctx;
        auto x=r.create_worker(ctx).value(), y=r.create_worker(ctx).value();
        CHECK(r.start(x)); CHECK(r.start(y)); CHECK(t.start==1); CHECK(r.snapshot(ctx).value().incarnation==1);
        CHECK(r.stop(x)); CHECK(r.snapshot(y).value().state==State::ready); CHECK(t.stop==0);
        CHECK(r.stop(ctx)); CHECK(t.stop==1 && t.destroyed==1); CHECK(r.start(y)); CHECK(r.snapshot(ctx).value().incarnation==2);
        t.fail_stop=true; CHECK(r.stop(ctx).code==ErrorCode::cleanup_pending); CHECK(t.destroyed==1);
        CHECK(r.start(ctx).code==ErrorCode::invalid_state); CHECK(r.remove(ctx).code==ErrorCode::invalid_state);
        t.fail_stop=false; CHECK(r.stop(ctx)); CHECK(t.destroyed==2); CHECK(r.close());
    }
    CHECK(t.factories==0);
    {
        RuntimeOptions small; small.max_depth=1; small.max_children=1; small.max_domains=1;
        small.max_contexts=2; small.max_workers_per_context=1; small.max_processes=2;
        Runtime r(std::move(small)); auto root=r.root(); auto domain=r.create_domain(root).value();
        CHECK(r.snapshot(domain).value().parent==root); CHECK(r.snapshot(domain).value().depth==1);
        CHECK(r.create_domain(domain).status().code==ErrorCode::resource_exhausted);
        CHECK(r.create_domain(root).status().code==ErrorCode::resource_exhausted);
        CHECK(r.remove(root).code==ErrorCode::invalid_state);
        CHECK(r.snapshot(DomainId{}).status().code==ErrorCode::stale_handle);
        CHECK(r.create_context(b.root()).status().code==ErrorCode::stale_handle);
        CHECK(r.create_worker(ContextId{}).status().code==ErrorCode::stale_handle);
        CHECK(r.snapshot(ContextId{}).status().code==ErrorCode::stale_handle);
        CHECK(r.create_context(root,{Placement::host,0,1,{}}).status().code==ErrorCode::invalid_configuration);
        CHECK(r.create_context(root,{Placement::host,1,2,{}}).status().code==ErrorCode::invalid_configuration);
        CHECK(r.create_context(root,{Placement::child,1,1,{}}).status().code==ErrorCode::invalid_configuration);
        CHECK(r.create_context(root,{Placement::process_group,1,2,{}}).status().code==ErrorCode::invalid_configuration);
        CHECK(r.create_context(root,{static_cast<Placement>(99),1,1,{}}).status().code==ErrorCode::invalid_configuration);
        auto ctx=r.create_context(domain,{Placement::process_group,2,2,"child"}).value();
        CHECK(r.create_context(root,{Placement::child,1,1,"child"}).status().code==ErrorCode::resource_exhausted);
        auto w=r.create_worker(ctx).value(); CHECK(r.create_worker(ctx).status().code==ErrorCode::resource_exhausted);
        CHECK(r.remove(domain).code==ErrorCode::invalid_state); CHECK(r.remove(ctx).code==ErrorCode::invalid_state);
        auto priv=r.create_worker(WorkerPlan::local(root,3)).value(); auto pc=r.snapshot(priv).value().context;
        CHECK(r.snapshot(pc).value().spec.lanes==3); CHECK(r.create_worker(pc).status().code==ErrorCode::invalid_state);
        CHECK(r.create_context(root).status().code==ErrorCode::resource_exhausted);
        CHECK(r.remove(priv)); CHECK(r.snapshot(pc).status().code==ErrorCode::stale_handle);
        CHECK(r.remove(w)); CHECK(r.remove(ctx)); CHECK(r.remove(domain));
        CHECK(r.create_worker(WorkerPlan::process(root,"child",4))); CHECK(r.close());
        CHECK(r.start(w).code==ErrorCode::invalid_state); CHECK(r.stop(w).code==ErrorCode::invalid_state);
        CHECK(r.remove(w).code==ErrorCode::invalid_state); CHECK(r.create_context(root).status().code==ErrorCode::invalid_state);
        CHECK(r.create_worker(pc).status().code==ErrorCode::invalid_state);
        CHECK(r.create_worker(WorkerPlan::local(root)).status().code==ErrorCode::invalid_state);
        CHECK(r.start(pc).code==ErrorCode::invalid_state); CHECK(r.stop(pc).code==ErrorCode::invalid_state);
        CHECK(r.remove(pc).code==ErrorCode::invalid_state); CHECK(r.remove(domain).code==ErrorCode::invalid_state);
    }
    {
        Trace x; RuntimeOptions opts; opts.host_factory=own(std::make_unique<Factory>(x));
        opts.process_factory=ComponentSelection<ExecutionFactory>::disabled();
        Runtime r(std::move(opts)); auto w=r.create_worker(WorkerPlan::local(r.root())).value(); auto c=r.snapshot(w).value().context;
        x.unsupported=true; CHECK(r.start(w).code==ErrorCode::unsupported_feature); CHECK(x.provision==0);
        x.unsupported=false; x.reject_factory=true; CHECK(r.start(w).code==ErrorCode::resource_exhausted); x.reject_factory=false; x.null_lease=true; CHECK(r.start(w).code==ErrorCode::component_error);
        x.null_lease=false; x.throw_factory=true; CHECK(r.start(w).code==ErrorCode::component_error);
        x.throw_factory=false; x.throw_start=true; CHECK(r.start(w).code==ErrorCode::component_error); CHECK(x.stop==1 && x.destroyed==1);
        x.throw_start=false; x.fail_start=true; x.fail_stop=true; CHECK(r.start(w).code==ErrorCode::cleanup_pending);
        CHECK(r.snapshot(c).value().last_status.code==ErrorCode::termination_failed);
        CHECK(r.start(w).code==ErrorCode::invalid_state); CHECK(r.remove(w).code==ErrorCode::invalid_state);
        x.fail_stop=false; CHECK(r.stop(w)); CHECK(x.destroyed==2); x.fail_start=false;
        CHECK(r.start(w)); CHECK(r.start(w)); CHECK(x.start==3); CHECK(r.remove(w).code==ErrorCode::invalid_state);
        auto p=r.create_worker(WorkerPlan::process(r.root(),"child")).value(); CHECK(r.start(p).code==ErrorCode::unsupported_feature);
        x.throw_stop=true; CHECK(r.close().code==ErrorCode::cleanup_pending); CHECK(x.factories==0);
        CHECK(r.create_domain(r.root()).status().code==ErrorCode::invalid_state);
        CHECK(r.start(w).code==ErrorCode::invalid_state);
        x.throw_stop=false; CHECK(r.close()); CHECK(x.destroyed==3); CHECK(x.factories==1);
    }
    {
        Trace x; Factory f(x); RuntimeOptions opts; opts.custom_factory=borrow(f);
        Runtime r(std::move(opts)); auto c=r.create_context(r.root(),{Placement::custom,1,1,{}}).value();
        CHECK(r.start(c)); CHECK(r.remove(c).code==ErrorCode::invalid_state); CHECK(r.stop(c)); CHECK(r.remove(c));
        CHECK(r.start(c).code==ErrorCode::stale_handle); CHECK(r.stop(c).code==ErrorCode::stale_handle);
        CHECK(r.remove(c).code==ErrorCode::stale_handle); CHECK(r.remove(WorkerId{}).code==ErrorCode::stale_handle);
        CHECK(r.start(WorkerId{}).code==ErrorCode::stale_handle); CHECK(r.stop(WorkerId{}).code==ErrorCode::stale_handle);
        CHECK(r.remove(DomainId{}).code==ErrorCode::stale_handle);
    }
    {
        RuntimeOptions opts; opts.host_factory=own(std::unique_ptr<ExecutionFactory>{}); Runtime r(std::move(opts));
        auto c=r.create_context(r.root()).value(); CHECK(r.start(c).code==ErrorCode::invalid_configuration);
        auto a=ComponentSelection<ExecutionFactory>::disabled(); auto b=std::move(a); a=std::move(b);
        CHECK(a.mode()==Selection::Disabled); CHECK(a.get()==nullptr);
        Result<int> invalid(Status{}); CHECK(!invalid); CHECK(invalid.status().code==ErrorCode::invalid_configuration);
        try { RuntimeOptions bad; bad.max_depth=0; Runtime invalid(std::move(bad)); CHECK(false); } catch(const std::invalid_argument&) {}
    }
    {
        detail::IdentitySequence seq(std::numeric_limits<std::uint64_t>::max()-1);
        CHECK(seq.next_or_throw()==std::numeric_limits<std::uint64_t>::max()-1);
        CHECK(!seq.next());
        try { (void)seq.next_or_throw(); CHECK(false); } catch(const std::overflow_error&) {}
        Runtime r; CHECK(r.create_worker(WorkerPlan::local(r.root(),0)).status().code==ErrorCode::invalid_configuration);
        CHECK(r.create_worker(WorkerPlan::local(r.root())));
    }
    {
        Trace x; Factory f(x); RuntimeOptions opts; opts.host_factory=borrow(f);
        Runtime r(std::move(opts)); auto c=r.create_context(r.root()).value();
        std::latch entered(1), release(1); x.entered=&entered; x.release=&release;
        auto starter=std::async(std::launch::async,[&] { return r.start(c); }); entered.wait();
        CHECK(r.snapshot(c).value().state==State::starting);
        CHECK(r.start(c).code==ErrorCode::busy);
        CHECK(r.close().code==ErrorCode::busy);
        CHECK(r.create_domain(r.root()).status().code==ErrorCode::busy);
        release.count_down(); CHECK(starter.get()); x.entered=nullptr;
        auto c2=r.create_context(r.root()).value(); x.fail_start=true;
        CHECK(r.start(c2).code==ErrorCode::startup_failed);
        CHECK(r.snapshot(c).value().state==State::ready); CHECK(r.snapshot(c2).value().state==State::failed);
        CHECK(r.close()); CHECK(x.destroyed==2);
    }
    std::cout << "U03a state core PASS\n";
}
