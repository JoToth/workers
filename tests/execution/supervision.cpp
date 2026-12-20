#include <Workers/execution/runtime.hpp>
#include <atomic>
#include <cstdlib>
#include <future>
#include <iostream>
#include <latch>
#include <stdexcept>
using namespace Workers::execution;
#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " << #x << '\n'; std::abort(); } } while(false)
struct Factory final : ExecutionFactory {
    Status failure{ErrorCode::startup_failed, Phase::startup};
    bool fail_stop{}, fail_validate{}, fail_provision{};
    int starts{}, stops{};
    struct Lease final : ExecutionLease {
        Factory& f;
        explicit Lease(Factory& f):f(f) {}
        Status start() override { ++f.starts; return f.failure; }
        Status stop() override { ++f.stops; return f.fail_stop ? Status{ErrorCode::termination_failed} : Status{}; }
    };
    Status validate(const ContextSpec&) override { return fail_validate ? failure : Status{}; }
    Result<std::unique_ptr<ExecutionLease>> provision(const ContextSpec&) override {
        if (fail_provision) return failure;
        return std::unique_ptr<ExecutionLease>(new Lease(*this));
    }
};
struct Policy final : SupervisorPolicy {
    enum Mode { retry, decline, reject, throws, invalid, block } mode{retry};
    int calls{}; int* destroyed{}; Runtime* runtime{};
    std::latch entered{1}, release{1};
    ~Policy() override { if (destroyed) ++*destroyed; }
    Result<RecoveryDecision> decide(const StartupFailure& event) override {
        ++calls;
        CHECK(event.status.code == ErrorCode::startup_failed && event.status.phase == Phase::startup);
        CHECK(event.attempts < event.limit);
        if (runtime) {
            auto s=runtime->snapshot(event.context).value();
            CHECK(s.state==State::failed && s.incarnation==event.incarnation && s.startup_retries==event.attempts);
            CHECK(runtime->recover_startup(event.context).code==ErrorCode::busy);
            CHECK(runtime->stop(event.context).code==ErrorCode::busy);
            CHECK(runtime->close().code==ErrorCode::busy);
        }
        if (mode==decline) return RecoveryDecision::decline;
        if (mode==reject) return Status{ErrorCode::permission_denied};
        if (mode==throws) throw std::runtime_error("policy");
        if (mode==invalid) return static_cast<RecoveryDecision>(99);
        if (mode==block) { entered.count_down(); release.wait(); }
        return RecoveryDecision::retry;
    }
};
int main() {
    Factory f; Policy p; RuntimeOptions opts; opts.host_factory=borrow(f); opts.supervision=borrow(p);
    Runtime r(std::move(opts)); p.runtime=&r;
    ContextSpec spec; spec.max_startup_retries=2;
    auto c=r.create_context(r.root(),spec).value();
    auto w=r.create_worker(c).value();
    CHECK(r.recover_startup({}).code==ErrorCode::stale_handle);
    CHECK(r.recover_startup(c).code==ErrorCode::invalid_state);
    ContextSpec excessive; excessive.max_startup_retries=65;
    CHECK(r.create_context(r.root(),excessive).status().code==ErrorCode::invalid_configuration);
    CHECK(r.start(w).code==ErrorCode::startup_failed); CHECK(p.calls==0 && f.starts==1 && f.stops==1);
    p.mode=Policy::decline; CHECK(r.recover_startup(c).code==ErrorCode::permission_denied);
    p.mode=Policy::reject; CHECK(r.recover_startup(c).code==ErrorCode::permission_denied);
    p.mode=Policy::throws; CHECK(r.recover_startup(c).code==ErrorCode::component_error);
    p.mode=Policy::invalid; CHECK(r.recover_startup(c).code==ErrorCode::component_error);
    CHECK(r.snapshot(c).value().startup_retries==0 && f.starts==1);
    p.mode=Policy::retry; CHECK(r.recover_startup(c).code==ErrorCode::startup_failed);
    CHECK(r.snapshot(c).value().startup_retries==1 && f.starts==2 && f.stops==2);
    CHECK(r.recover_startup(c).code==ErrorCode::startup_failed);
    CHECK(r.recover_startup(c).code==ErrorCode::resource_exhausted && p.calls==6 && f.starts==3);
    CHECK(r.start(c).code==ErrorCode::startup_failed); CHECK(r.snapshot(c).value().startup_retries==0);
    auto other=r.create_context(r.root(),spec).value();
    p.mode=Policy::block; auto pending=std::async(std::launch::async,[&]{return r.recover_startup(c);});
    p.entered.wait(); CHECK(r.start(other).code==ErrorCode::startup_failed); CHECK(r.stop(other));
    f.failure={}; p.release.count_down(); CHECK(pending.get());
    auto s=r.snapshot(c).value(); CHECK(s.state==State::ready && s.startup_retries==1);
    CHECK(r.snapshot(w).value().state==State::failed); CHECK(r.start(w));
    CHECK(r.recover_startup(c).code==ErrorCode::invalid_state); CHECK(r.stop(c));
    f.failure={ErrorCode::startup_failed,Phase::startup}; f.fail_stop=true;
    CHECK(r.start(c).code==ErrorCode::cleanup_pending); CHECK(r.recover_startup(c).code==ErrorCode::invalid_state);
    f.fail_stop=false; CHECK(r.stop(c)); CHECK(r.recover_startup(c).code==ErrorCode::invalid_state);
    f.fail_validate=true; CHECK(r.start(c).code==ErrorCode::startup_failed); CHECK(r.recover_startup(c).code==ErrorCode::invalid_state); f.fail_validate=false;
    f.fail_provision=true; CHECK(r.start(c).code==ErrorCode::startup_failed); CHECK(r.recover_startup(c).code==ErrorCode::invalid_state); f.fail_provision=false;
    f.failure={ErrorCode::policy_verification_failed,Phase::startup}; CHECK(r.start(c).code==ErrorCode::policy_verification_failed); CHECK(r.recover_startup(c).code==ErrorCode::invalid_state);
    f.failure={ErrorCode::startup_failed,Phase::startup};
    CHECK(r.close()); CHECK(r.recover_startup(c).code==ErrorCode::invalid_state);
    for (auto mode : {Selection::Default,Selection::Disabled,Selection::Owned}) {
        RuntimeOptions o; o.host_factory=borrow(f);
        if(mode==Selection::Disabled) o.supervision=ComponentSelection<SupervisorPolicy>::disabled();
        if(mode==Selection::Owned) o.supervision=own(std::unique_ptr<SupervisorPolicy>{});
        Runtime x(std::move(o)); auto a=x.create_context(x.root(),spec).value(); auto b=x.create_context(x.root()).value();
        CHECK(x.start(a).code==ErrorCode::startup_failed); CHECK(x.start(b).code==ErrorCode::startup_failed);
        CHECK(x.recover_startup(b).code==ErrorCode::resource_exhausted);
        auto expected=mode==Selection::Default?ErrorCode::startup_failed:mode==Selection::Disabled?ErrorCode::unsupported_feature:ErrorCode::invalid_configuration;
        CHECK(x.recover_startup(a).code==expected); CHECK(x.close());
    }
    int destroyed=0;
    { RuntimeOptions o; o.host_factory=borrow(f); auto owned=std::make_unique<Policy>(); owned->destroyed=&destroyed; o.supervision=own(std::move(owned));
      Runtime x(std::move(o)); auto a=x.create_context(x.root(),spec).value(); CHECK(x.start(a).code==ErrorCode::startup_failed);
      f.fail_stop=true; CHECK(x.recover_startup(a).code==ErrorCode::cleanup_pending);
      CHECK(x.close().code==ErrorCode::cleanup_pending && destroyed==0);
      f.fail_stop=false; CHECK(x.close() && destroyed==1); }
    CHECK(destroyed==1);
    std::cout << "U03b2c startup recovery policy PASS\n";
}
