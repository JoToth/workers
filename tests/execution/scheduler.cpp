#include <Workers/execution/runtime.hpp>
#include <atomic>
#include <cstdlib>
#include <future>
#include <iostream>
#include <latch>
#include <stdexcept>
using namespace Workers::execution;
#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " << #x << '\n'; std::abort(); } } while(false)
struct Lease final : ExecutionLease {
    bool& fail_stop;
    explicit Lease(bool& fail):fail_stop(fail) {}
    Status start() override { return {}; }
    Status stop() override { return fail_stop ? Status{ErrorCode::termination_failed} : Status{}; }
};
struct Factory final : ExecutionFactory {
    bool fail_stop{};
    Status validate(const ContextSpec&) override { return {}; }
    Result<std::unique_ptr<ExecutionLease>> provision(const ContextSpec&) override { return std::unique_ptr<ExecutionLease>(new Lease(fail_stop)); }
};
struct Choice final : Scheduler {
    enum Mode { last, wrong, reject, throws, block };
    Mode mode{last}; WorkerId wrong_id; Runtime* runtime{};
    std::atomic<int> calls{}; int* destroyed{};
    std::latch entered{1}, release{1};
    ~Choice() override { if (destroyed) ++*destroyed; }
    Result<WorkerId> select(std::span<const WorkerCandidate> candidates) override {
        ++calls;
        CHECK(!candidates.empty());
        if (runtime) {
            for (const auto& candidate : candidates) {
                auto w = runtime->snapshot(candidate.worker);
                auto c = runtime->snapshot(candidate.context);
                CHECK(w && c && w.value().context == candidate.context);
                CHECK(c.value().domain == candidate.domain && c.value().spec.lanes == candidate.lanes);
                CHECK(c.value().spec.placement == candidate.placement);
            }
            CHECK(runtime->close().code == ErrorCode::busy);
        }
        if (mode == wrong) return wrong_id;
        if (mode == reject) return Status{ErrorCode::resource_exhausted};
        if (mode == throws) throw std::runtime_error("scheduler");
        if (mode == block && candidates.size() > 1) { entered.count_down(); release.wait(); }
        return candidates.back().worker;
    }
};
int main() {
    Factory f; Choice s;
    RuntimeOptions opts; opts.host_factory = borrow(f); opts.scheduler = borrow(s);
    Runtime r(std::move(opts)); s.runtime = &r;
    auto d = r.create_domain(r.root()).value();
    auto a = r.create_worker(WorkerPlan::local(d, 1)).value();
    auto b = r.create_worker(WorkerPlan::local(r.root(), 2)).value();
    CHECK(r.try_get_worker().status().code == ErrorCode::worker_unavailable && s.calls == 0);
    CHECK(r.start(a)); CHECK(r.start(b));
    CHECK(r.try_get_worker().value() == b);
    CHECK(r.try_get_worker({.domain=d}).value() == a);
    CHECK(r.try_get_worker({.lanes=1}).value() == a);
    CHECK(r.try_get_worker({.isolation=IsolationRequirement::required}).status().code == ErrorCode::unsupported_feature);
    s.mode = Choice::wrong; s.wrong_id = b;
    CHECK(r.try_get_worker({.domain=d}).status().code == ErrorCode::component_error);
    s.wrong_id = {};
    CHECK(r.try_get_worker().status().code == ErrorCode::component_error);
    s.mode = Choice::reject; CHECK(r.try_get_worker().status().code == ErrorCode::resource_exhausted);
    s.mode = Choice::throws; CHECK(r.try_get_worker().status().code == ErrorCode::component_error);
    s.mode = Choice::block;
    auto pending = std::async(std::launch::async,[&]{return r.try_get_worker();});
    s.entered.wait(); CHECK(r.try_get_worker({.domain=d}).value()==a);
    CHECK(r.close().code == ErrorCode::busy); CHECK(r.stop(b)); CHECK(r.start(b)); // New incarnation, old candidate invalid.
    CHECK(r.remove(a).code == ErrorCode::busy);
    s.release.count_down(); CHECK(pending.get().status().code == ErrorCode::worker_unavailable);
    CHECK(r.close()); CHECK(r.try_get_worker().status().code == ErrorCode::invalid_state);
    // Disabled and null-owned must not silently fall back.
    RuntimeOptions disabled; disabled.host_factory=borrow(f); disabled.scheduler=ComponentSelection<Scheduler>::disabled();
    Runtime dr(std::move(disabled)); auto dw=dr.create_worker(WorkerPlan::local(dr.root())).value(); CHECK(dr.start(dw));
    CHECK(dr.try_get_worker().status().code == ErrorCode::unsupported_feature);
    RuntimeOptions null; null.host_factory=borrow(f); null.scheduler=own(std::unique_ptr<Scheduler>{});
    Runtime nr(std::move(null)); auto nw=nr.create_worker(WorkerPlan::local(nr.root())).value(); CHECK(nr.start(nw));
    CHECK(nr.try_get_worker().status().code == ErrorCode::invalid_configuration);
    int destroyed=0;
    { RuntimeOptions own_opts; own_opts.host_factory=borrow(f); auto owned=std::make_unique<Choice>(); owned->destroyed=&destroyed;
      own_opts.scheduler=own(std::move(owned)); Runtime owned_r(std::move(own_opts));
      auto w=owned_r.create_worker(WorkerPlan::local(owned_r.root())).value(); CHECK(owned_r.start(w)); CHECK(owned_r.try_get_worker().value()==w);
      CHECK(destroyed==0); f.fail_stop=true;
      CHECK(owned_r.close().code == ErrorCode::cleanup_pending); CHECK(destroyed==0);
      CHECK(owned_r.try_get_worker().status().code == ErrorCode::invalid_state);
      f.fail_stop=false; CHECK(owned_r.close()); CHECK(destroyed==1); }
    CHECK(destroyed==1);
    std::cout << "U03b2b scheduler contract PASS\n";
}
