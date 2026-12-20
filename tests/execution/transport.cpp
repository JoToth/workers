#include <Workers/execution/runtime.hpp>
#include <atomic>
#include <future>
#include <latch>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <vector>
using namespace Workers::execution;
#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " << #x << '\n'; std::abort(); } } while(false)
struct Trace {
    enum Mode { ok, reject, throws, null_value } validate{}, provision{}, start{}, close{}, stop{}, verify{};
    std::vector<int> events;
    Runtime* runtime{}; ContextId context{};
    int factory_destroyed{}, transport_destroyed{};
    std::uint64_t incarnation{}; ContextId last_binding{};
};
Status outcome(Trace::Mode mode, ErrorCode code) {
    if (mode == Trace::throws) throw std::runtime_error("test");
    return mode == Trace::reject ? Status{code} : Status{};
}
struct Lease final : ExecutionLease {
    Trace& t; explicit Lease(Trace& t):t(t) {}
    Status start() override { t.events.push_back(4); return {}; }
    Status stop() override { t.events.push_back(8); return outcome(t.stop,ErrorCode::termination_failed); }
};
struct Factory final : ExecutionFactory {
    Trace& t; explicit Factory(Trace& t):t(t) {}
    Status validate(const ContextSpec&) override { t.events.push_back(1); return {}; }
    lease_provision_t provision(const ContextSpec&) override { t.events.push_back(3); return std::unique_ptr<ExecutionLease>(new Lease(t)); }
    lease_provision_t provision_with_policy(const ContextSpec& s,const IsolationLease&) override { return provision(s); }
};
struct Policy final : IsolationLease {
    Trace& t; explicit Policy(Trace& t):t(t) {}
    Status verify(const ExecutionLease&) override { t.events.push_back(9); return outcome(t.verify,ErrorCode::policy_verification_failed); }
    Status release() override { t.events.push_back(10); return {}; }
};
struct Provider final : IsolationProvider {
    Trace& t; explicit Provider(Trace& t):t(t) {}
    isolation_provision_t prepare(const ContextSpec&) override { return std::unique_ptr<IsolationLease>(new Policy(t)); }
};
struct Session final : Transport {
    Trace& t; explicit Session(Trace& t):t(t) {}
    ~Session() override { ++t.transport_destroyed; }
    Status start() override {
        t.events.push_back(6);
        if(t.runtime) { CHECK(t.runtime->snapshot(t.context).value().state==State::starting); CHECK(!t.runtime->snapshot(t.context).value().transport_ready); CHECK(t.runtime->stop(t.context).code==ErrorCode::busy); }
        return outcome(t.start,ErrorCode::handshake_failed);
    }
    Status close() override {
        t.events.push_back(7);
        if(t.runtime) { CHECK(t.runtime->snapshot(t.context).value().state==State::stopping); CHECK(!t.runtime->snapshot(t.context).value().transport_ready); }
        return outcome(t.close,ErrorCode::transport_error);
    }
};
struct TransportImpl final : TransportFactory {
    Trace& t; explicit TransportImpl(Trace& t):t(t) {}
    ~TransportImpl() override { ++t.factory_destroyed; }
    Status validate(const TransportSpec& spec) override { t.events.push_back(2); CHECK(spec.max_message_bytes==4096); return outcome(t.validate,ErrorCode::invalid_configuration); }
    transport_provision_t provision(const TransportBinding& binding,const TransportSpec& spec,const ExecutionLease& lease) override {
        t.events.push_back(5); CHECK(spec.max_message_bytes==4096); CHECK(dynamic_cast<const Lease*>(&lease));
        CHECK(binding.incarnation>0); if (binding.context==t.last_binding) CHECK(binding.incarnation>t.incarnation); t.incarnation=binding.incarnation; t.last_binding=binding.context;
        if(t.runtime) { CHECK(binding.context==t.context); CHECK(binding.domain==t.runtime->root()); CHECK(t.runtime->snapshot(binding.context).value().incarnation==binding.incarnation); }
        auto s=outcome(t.provision,ErrorCode::transport_error); if(!s) return s;
        if(t.provision==Trace::null_value) return std::unique_ptr<Transport>{};
        return std::unique_ptr<Transport>(new Session(t));
    }
};
struct PlainLease final : ExecutionLease {
    Status start() override { return {}; }
    Status stop() override { return {}; }
};
struct PlainFactory final : ExecutionFactory {
    Status validate(const ContextSpec&) override { return {}; }
    lease_provision_t provision(const ContextSpec&) override { return std::unique_ptr<ExecutionLease>(new PlainLease); }
};
struct BlockingSession final : Transport {
    std::latch* entered; std::latch* resume;
    BlockingSession(std::latch* e, std::latch* r):entered(e),resume(r) {}
    Status start() override { if(entered) { entered->count_down(); resume->wait(); } return {}; }
    Status close() override { return {}; }
};
struct BlockingFactory final : TransportFactory {
    std::atomic<unsigned> calls{};
    std::latch entered{1}, resume{1};
    Status validate(const TransportSpec&) override { return {}; }
    transport_provision_t provision(const TransportBinding&,const TransportSpec&,const ExecutionLease&) override {
        bool first=calls.fetch_add(1)==0;
        return std::unique_ptr<Transport>(new BlockingSession(first?&entered:nullptr,first?&resume:nullptr));
    }
};
int main() {
    Trace t; Factory f(t); RuntimeOptions o; o.host_factory=borrow(f); o.transport_factory=own(std::make_unique<TransportImpl>(t)); Runtime r(std::move(o));
    ContextSpec spec; spec.transport=TransportSpec{4096}; spec.max_startup_retries=2; auto c=r.create_context(r.root(),spec).value(); auto w=r.create_worker(c).value(); t.runtime=&r; t.context=c;
    CHECK(r.start(w)); CHECK((t.events==std::vector<int>{1,2,3,4,5,6})); CHECK(r.snapshot(c).value().transport_ready);
    t.close=Trace::reject; CHECK(r.stop(c).code==ErrorCode::cleanup_pending); CHECK(t.events.back()==7 && t.transport_destroyed==0); CHECK(!r.snapshot(c).value().transport_ready);
    CHECK(r.start(c).code==ErrorCode::invalid_state); CHECK(r.remove(c).code==ErrorCode::invalid_state);
    t.close=Trace::throws; CHECK(r.close().code==ErrorCode::cleanup_pending); CHECK(t.events.back()==7 && t.factory_destroyed==0);
    t.close=Trace::ok; t.stop=Trace::reject; CHECK(r.close().code==ErrorCode::cleanup_pending); CHECK(t.events.back()==8 && t.transport_destroyed==1 && t.factory_destroyed==0);
    auto size=t.events.size(); t.stop=Trace::ok; CHECK(r.close()); CHECK(t.events.size()==size+1 && t.events.back()==8 && t.factory_destroyed==1);
    Trace u; Factory g(u); TransportImpl transport(u); Provider p(u); RuntimeOptions b; b.host_factory=borrow(g); b.process_factory=borrow(g); b.transport_factory=borrow(transport); b.isolation_provider=borrow(p); Runtime x(std::move(b));
    auto a=x.create_context(x.root(),spec).value();
    for(auto mode:{Trace::reject,Trace::throws}) { u.validate=mode; u.events.clear(); CHECK(!x.start(a)); CHECK((u.events==std::vector<int>{1,2})); }
    u.validate=Trace::ok;
    for(auto mode:{Trace::reject,Trace::throws,Trace::null_value}) { u.provision=mode; u.events.clear(); CHECK(!x.start(a)); CHECK((u.events==std::vector<int>{1,2,3,4,5,8})); CHECK(x.snapshot(a).value().state==State::failed); }
    u.provision=Trace::ok;
    for(auto mode:{Trace::reject,Trace::throws}) { u.start=mode; u.events.clear(); CHECK(!x.start(a)); CHECK((u.events==std::vector<int>{1,2,3,4,5,6,7,8})); CHECK(x.recover_startup(a).code==ErrorCode::invalid_state); }
    u.start=Trace::reject; u.close=Trace::reject; CHECK(x.start(a).code==ErrorCode::cleanup_pending); u.close=Trace::ok; CHECK(x.stop(a)); u.start=Trace::ok;
    CHECK(x.start(a)); CHECK(x.stop(a)); CHECK(x.remove(a));
    auto isolated=spec; isolated.placement=Placement::child; isolated.executable="test"; isolated.isolation=IsolationRequirement::provider_managed;
    auto k=x.create_context(x.root(),isolated).value(); u.events.clear(); CHECK(x.start(k)); CHECK((u.events==std::vector<int>{1,2,3,4,9,5,6})); CHECK(x.stop(k)); CHECK((u.events==std::vector<int>{1,2,3,4,9,5,6,7,8,10}));
    u.verify=Trace::reject; u.events.clear(); CHECK(x.start(k).code==ErrorCode::policy_verification_failed); CHECK((u.events==std::vector<int>{1,2,3,4,9,8,10})); CHECK(!x.snapshot(k).value().transport_ready); u.verify=Trace::ok;
    auto local=x.create_context(x.root()).value(); u.events.clear(); CHECK(x.start(local)); CHECK((u.events==std::vector<int>{1,3,4})); CHECK(!x.snapshot(local).value().transport_ready); CHECK(x.stop(local));
    spec.transport=TransportSpec{0}; CHECK(x.create_context(x.root(),spec).status().code==ErrorCode::invalid_configuration); spec.transport=TransportSpec{4096}; CHECK(x.close());
    for(auto mode:{Selection::Default,Selection::Disabled,Selection::Owned}) {
        RuntimeOptions opts; opts.host_factory=borrow(g); if(mode==Selection::Disabled) opts.transport_factory=ComponentSelection<TransportFactory>::disabled(); if(mode==Selection::Owned) opts.transport_factory=own(std::unique_ptr<TransportFactory>{});
        Runtime rt(std::move(opts)); auto id=rt.create_context(rt.root(),spec).value(); u.events.clear(); CHECK(rt.start(id).code==(mode==Selection::Owned?ErrorCode::invalid_configuration:ErrorCode::unsupported_feature)); CHECK((u.events==std::vector<int>{1})); CHECK(rt.close());
    }
    PlainFactory pf; BlockingFactory bf; RuntimeOptions concurrency; concurrency.host_factory=borrow(pf); concurrency.transport_factory=borrow(bf); Runtime parallel(std::move(concurrency));
    auto first=parallel.create_context(parallel.root(),spec).value(); auto second=parallel.create_context(parallel.root(),spec).value();
    auto running=std::async(std::launch::async,[&]{return parallel.start(first);}); bf.entered.wait();
    CHECK(parallel.snapshot(first).value().state==State::starting); CHECK(parallel.stop(first).code==ErrorCode::busy);
    CHECK(parallel.start(second)); CHECK(parallel.snapshot(second).value().transport_ready); CHECK(parallel.stop(second));
    CHECK(parallel.close().code==ErrorCode::busy); bf.resume.count_down(); CHECK(running.get()); CHECK(parallel.close());
    std::cout << "Transport lifecycle PASS\n";
}
