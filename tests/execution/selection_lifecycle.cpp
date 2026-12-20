#include <Workers/execution/runtime.hpp>
#include <atomic>
#include <cstdlib>
#include <future>
#include <iostream>
#include <latch>
using namespace Workers::execution;
#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " << #x << '\n'; std::exit(1); } } while(false)
struct Gate { std::latch entered{1}, release{1}; std::atomic<int> starts{}, stops{}, destroyed{}; };
struct Lease final : ExecutionLease {
    Gate& g; bool blocked;
    Lease(Gate& gate, bool block):g(gate),blocked(block){}
    ~Lease() override { ++g.destroyed; }
    Status start() override { ++g.starts; if(blocked) { g.entered.count_down(); g.release.wait(); } return {}; }
    Status stop() override { ++g.stops; return {}; }
};
struct Factory final : ExecutionFactory {
    Gate& g;
    explicit Factory(Gate& gate):g(gate){}
    Status validate(const ContextSpec&) override { return {}; }
    Result<std::unique_ptr<ExecutionLease>> provision(const ContextSpec& s) override { return std::unique_ptr<ExecutionLease>(new Lease(g,s.lanes==2)); }
};
int main() {
    Gate g; Factory f(g); RuntimeOptions o; o.host_factory=borrow(f); Runtime r(std::move(o));
    auto d=r.create_domain(r.root()).value();
    auto a=r.create_worker(WorkerPlan::local(d,2)).value();
    auto b=r.create_worker(WorkerPlan::local(r.root(),3)).value();
    auto c=r.snapshot(a).value().context;
    CHECK(r.try_get_worker().status().code==ErrorCode::worker_unavailable);
    auto pending=std::async(std::launch::async,[&]{return r.start(a);}); g.entered.wait();
    CHECK(r.start(a).code==ErrorCode::busy);
    CHECK(r.stop(c).code==ErrorCode::busy);
    CHECK(r.close().code==ErrorCode::busy);
    CHECK(r.remove(a).code==ErrorCode::busy);
    CHECK(r.start(b)); // Independent context must not be blocked by A.
    CHECK(r.try_get_worker().value()==b);
    CHECK(r.try_get_worker({.domain=d}).status().code==ErrorCode::worker_unavailable);
    CHECK(r.try_get_worker({.placement=Placement::host,.lanes=3}).value()==b);
    CHECK(r.try_get_worker({.placement=Placement::child}).status().code==ErrorCode::worker_unavailable);
    CHECK(r.try_get_worker({.lanes=0}).status().code==ErrorCode::invalid_configuration);
    CHECK(r.try_get_worker({.isolation=IsolationRequirement::required}).status().code==ErrorCode::unsupported_feature);
    CHECK(r.try_get_worker({.isolation=IsolationRequirement::none}));
    CHECK(r.try_get_worker({.thread_type=ThreadType::dedicated}).status().code==ErrorCode::worker_unavailable);
    CHECK(r.try_get_worker({.placement=static_cast<Placement>(99)}).status().code==ErrorCode::invalid_configuration);
    Runtime other;
    CHECK(r.try_get_worker({.domain=other.root()}).status().code==ErrorCode::stale_handle);
    CHECK(r.stop(b)); CHECK(!r.try_get_worker());
    g.release.count_down(); CHECK(pending.get()); CHECK(r.try_get_worker().value()==a);
    CHECK(r.start(b)); CHECK(r.try_get_worker().value()==a); // Deterministic identity order.
    CHECK(r.try_get_worker({.domain=r.root()}).value()==b);
    CHECK(r.try_get_worker({.lanes=99}).status().code==ErrorCode::worker_unavailable);
    CHECK(r.close()); CHECK(g.starts==3 && g.stops==3 && g.destroyed==3);
    CHECK(r.try_get_worker().status().code==ErrorCode::invalid_state);
    std::cout << "U03b1 selection and independent lifecycle PASS\n";
}
