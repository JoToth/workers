#include <Workers/execution/runtime.hpp>
#include <Workers/worker/thread_pool.hpp>
#include "../../src/execution/host_backend.hpp"
#include <atomic>
#include <cstdlib>
#include <iostream>
#include <latch>
#include <memory>
#include <thread>
using namespace Workers::execution;
using namespace std::chrono_literals;
#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " << #x << '\n'; std::abort(); } } while(false)

template<class T> auto get(Request<T>& r) {
    CHECK(r.wait_until(std::chrono::steady_clock::now()+5s));
    return r.take_result();
}
struct CustomLease final : LocalExecutionLease {
    ThreadType type; int& calls; bool& reject; bool& throws;
    CustomLease(ThreadType t, int& c, bool& r, bool& e): type(t), calls(c), reject(r), throws(e) {}
    ThreadType thread_type() const noexcept override { return type; }
    Status start() override { return {}; }
    Status stop() override { return {}; }
    Status enqueue(std::packaged_task<void()> t) override {
        ++calls;
        if (throws) throw std::runtime_error("enqueue");
        if (reject) return {ErrorCode::resource_exhausted};
        t(); return {};
    }
};
struct CustomFactory final : ExecutionFactory {
    int calls{}; bool reject{}, throws{};
    Status validate(const ContextSpec&) override { return {}; }
    lease_provision_t provision(const ContextSpec& s) override {
        return std::unique_ptr<ExecutionLease>(std::make_unique<CustomLease>(s.thread_type,calls,reject,throws));
    }
};
int main() {
    Runtime r;
    CHECK(r.push([]{return 0;}).status().code==ErrorCode::worker_unavailable);
    ContextSpec spec; spec.lanes=2; spec.max_outstanding=2;
    auto c=r.create_context(r.root(),spec).value();
    auto a=r.create_worker(c).value(), b=r.create_worker(c).value();
    CHECK(r.start(a)); CHECK(r.start(b));
    CHECK(r.snapshot(c).value().local_thread_type==ThreadType::pooled);
    CHECK(r.try_get_worker({.thread_type=ThreadType::pooled}));
    CHECK(r.try_get_worker({.thread_type=ThreadType::dedicated}).status().code==ErrorCode::worker_unavailable);
    std::latch entered(2), release(1);
    std::atomic<int> side_effects{};
    auto fn=[&]{entered.count_down(); release.wait(); ++side_effects; return 42;};
    auto x=r.push({.worker=a},fn); CHECK(x);
    auto y=r.push({.worker=b},fn); CHECK(y);
    CHECK(x.value().id()!=y.value().id()); entered.wait();
    CHECK(!x.value().ready()); CHECK(x.value().take_result().status().code==ErrorCode::busy);
    CHECK(r.push([&]{++side_effects;}).status().code==ErrorCode::resource_exhausted);
    CHECK(r.stop(a).code==ErrorCode::busy);
    release.count_down(); CHECK(get(x.value()).value()==42); CHECK(get(y.value()).value()==42);
    CHECK(x.value().take_result().status().code==ErrorCode::result_consumed);
    CHECK(r.stop(c)); CHECK(side_effects==2); CHECK(!r.snapshot(c).value().local_thread_type);
    CHECK(r.start(a));
    CHECK(r.thread_counts(a).status().code==ErrorCode::invalid_state);
    auto invalid_owner=WorkerPlan::local(r.root()); invalid_owner.worker.owner_pool=a;
    CHECK(r.create_worker(invalid_owner).status().code==ErrorCode::invalid_configuration);
    // These tasks are independently consumed; the pool drains on stop.
    auto z=r.push({.worker=a},[p=std::make_unique<int>(7)]() mutable {return std::move(p);}); CHECK(z);
    CHECK(r.stop(c)); CHECK(*get(z.value()).value()==7);
    ContextSpec single; single.thread_type=ThreadType::dedicated;
    auto d=r.create_context(r.root(),single).value(); auto w=r.create_worker(d).value(); CHECK(r.start(w));
    CHECK(r.try_get_worker({.thread_type=ThreadType::dedicated}).value()==w);
    auto check=r.push({.thread_type=ThreadType::dedicated},[&]{
        CHECK(Workers::Worker::current_worker_id()==0);
        CHECK(r.stop(w).code==ErrorCode::would_deadlock);
        CHECK(r.stop(d).code==ErrorCode::would_deadlock);
        CHECK(r.close().code==ErrorCode::would_deadlock);
        return Status{ErrorCode::permission_denied};
    }); CHECK(check); auto v=get(check.value()); CHECK(v && v.value().code==ErrorCode::permission_denied);
    auto err=r.push([]()->int {throw std::runtime_error("test");}); CHECK(err);
    CHECK(get(err.value()).status().code==ErrorCode::task_failed);
    auto void_task=r.push([]{}); CHECK(void_task); CHECK(get(void_task.value()));
    CHECK(r.push({.placement=Placement::child},[]{std::abort();}).status().code==ErrorCode::unsupported_feature);
    CHECK(r.push({.isolation=IsolationRequirement::required},[]{std::abort();}).status().code==ErrorCode::unsupported_feature);
    CHECK(r.push({.worker=a},[]{std::abort();}).status().code==ErrorCode::worker_unavailable);
    CHECK(r.push({.worker=WorkerId{}},[]{std::abort();}).status().code==ErrorCode::stale_handle);
    CHECK(r.push({.worker=w,.lanes=0},[]{std::abort();}).status().code==ErrorCode::invalid_configuration);
    CHECK(r.push({.worker=w,.thread_type=static_cast<ThreadType>(99)},[]{std::abort();}).status().code==ErrorCode::invalid_configuration);
    CHECK(r.push({.worker=w,.lanes=2},[]{std::abort();}).status().code==ErrorCode::worker_unavailable);
    CHECK(r.push({.worker=w,.domain=DomainId{}},[]{std::abort();}).status().code==ErrorCode::stale_handle);
    auto other=r.create_domain(r.root()).value();
    CHECK(r.push({.worker=w,.domain=other},[]{std::abort();}).status().code==ErrorCode::worker_unavailable);
    CHECK(r.push({.worker=w,.thread_type=ThreadType::pooled},[]{std::abort();}).status().code==ErrorCode::worker_unavailable);
    ContextSpec invalid; invalid.thread_type=ThreadType::dedicated; invalid.lanes=2;
    CHECK(r.create_context(r.root(),invalid).status().code==ErrorCode::invalid_configuration);
    invalid.thread_type=ThreadType::pooled; invalid.max_outstanding=0;
    CHECK(r.create_context(r.root(),invalid).status().code==ErrorCode::invalid_configuration);
    invalid.max_outstanding=2; invalid.lanes=65;
    auto too_many=r.create_context(r.root(),invalid).value(); CHECK(r.start(too_many).code==ErrorCode::invalid_configuration);
    auto survivor=r.push([]{return 17;}); CHECK(survivor);
    CHECK(r.close()); CHECK(get(survivor.value()).value()==17); CHECK(r.push([]{}).status().code==ErrorCode::invalid_state);
    // User-provided backend, no built-in substitution.
    CustomFactory factory; RuntimeOptions opts; opts.host_factory=borrow(factory);
    Runtime custom(std::move(opts)); auto cw=custom.create_worker(WorkerPlan::local(custom.root())).value(); CHECK(custom.start(cw));
    factory.reject=true; CHECK(custom.push([]{std::abort();}).status().code==ErrorCode::resource_exhausted);
    factory.reject=false; factory.throws=true;
    CHECK(custom.push([]{std::abort();}).status().code==ErrorCode::component_error);
    factory.throws=false; auto own=custom.push([]{return 3;}); CHECK(own); CHECK(get(own.value()).value()==3); CHECK(factory.calls==3);
    CHECK(custom.close());
    struct BareLease final : ExecutionLease {
        Status start() override {return {};}
        Status stop() override {return {};}
    };
    struct BareFactory final : ExecutionFactory {
        Status validate(const ContextSpec&) override {return {};}
        lease_provision_t provision(const ContextSpec&) override {return std::unique_ptr<ExecutionLease>(std::make_unique<BareLease>());}
    } bare;
    RuntimeOptions bo; bo.host_factory=borrow(bare); Runtime br(std::move(bo));
    auto bw=br.create_worker(WorkerPlan::local(br.root())).value(); CHECK(br.start(bw));
    CHECK(br.push({.worker=bw},[]{std::abort();}).status().code==ErrorCode::unsupported_feature);
    CHECK(br.push([]{std::abort();}).status().code==ErrorCode::worker_unavailable);
    ContextSpec pinned; pinned.affinity={0};
    auto bare_context=br.create_context(br.root(),pinned).value();
    CHECK(br.start(bare_context).code==ErrorCode::unsupported_feature);
    CHECK(br.close());
    // A custom child factory cannot establish the native affinity contract.
    { RuntimeOptions options; options.process_factory=borrow(bare);
      Runtime child_runtime(std::move(options));
      ContextSpec spec; spec.placement=Placement::child; spec.executable="/bin/true"; spec.affinity={0};
      auto rejected=child_runtime.create_context(child_runtime.root(),spec);
      CHECK(!rejected && rejected.status().code==ErrorCode::unsupported_feature);
      CHECK(child_runtime.close()); }

    { Runtime owned;
      auto pool=owned.create_worker(WorkerPlan::local(owned.root())).value(); CHECK(owned.start(pool));
      auto plan=WorkerPlan::local(owned.root()); plan.worker.standalone_thread=true; plan.worker.owner_pool=pool;
      auto member=owned.create_worker(plan,[](std::stop_token){},false).value();
      auto context=owned.snapshot(member)->context;
      CHECK(owned.stop(pool)); CHECK(owned.start(context).code==ErrorCode::invalid_state);
      CHECK(owned.start(pool)); CHECK(owned.start(context)); CHECK(owned.stop(context)); CHECK(owned.close()); }
    Workers::execution::detail::HostFactory builtin;
    ContextSpec not_host; not_host.placement=Placement::child;
    CHECK(builtin.validate(not_host).code==ErrorCode::unsupported_feature);
    CHECK(builtin.provision(not_host).status().code==ErrorCode::unsupported_feature);
    // Capability mismatch and dropped task retirement are checked, not assumed.
    struct QueuedLease final : LocalExecutionLease {
        bool wrong, violate;
        std::packaged_task<void()> pending;
        explicit QueuedLease(bool w,bool v):wrong(w),violate(v){}
        ThreadType thread_type() const noexcept override {return wrong?ThreadType::dedicated:ThreadType::pooled;}
        Status start() override {return {};}
        Status stop() override {if(violate){violate=false;return {};}pending={};return {};}
        Status enqueue(std::packaged_task<void()> t) override {pending=std::move(t);return {};}
    };
    struct QueuedFactory final : ExecutionFactory {
        bool wrong{}, violate{};
        Status validate(const ContextSpec&) override {return {};}
        lease_provision_t provision(const ContextSpec&) override {return std::unique_ptr<ExecutionLease>(std::make_unique<QueuedLease>(wrong,violate));}
    } queued;
    RuntimeOptions qo; qo.host_factory=borrow(queued); Runtime q(std::move(qo));
    auto qw=q.create_worker(WorkerPlan::local(q.root())).value();
    queued.wrong=true; CHECK(q.start(qw).code==ErrorCode::component_error);
    queued.wrong=false;
    { ContextSpec spec; spec.affinity={0};
      auto context=q.create_context(q.root(),spec); CHECK(context);
      CHECK(q.start(*context).code==ErrorCode::component_error);
      CHECK(q.remove(*context)); }
    queued.violate=true; CHECK(q.start(qw));
    auto dropped=q.push([]{std::abort();}); CHECK(dropped);
    CHECK(q.stop(qw).code==ErrorCode::cleanup_pending); CHECK(!dropped.value().ready());
    CHECK(q.stop(qw)); CHECK(get(dropped.value()).code==ErrorCode::boundary_lost); CHECK(q.close());
}
