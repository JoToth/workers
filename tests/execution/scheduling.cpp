#include <Workers/Workers.hpp>
#include <cstdlib>
#include <iostream>
#include <latch>
#include <vector>
#include <array>
#include <future>
#include <atomic>
#include <stdexcept>
#include "../../src/execution/host_backend.hpp"
#if defined(__linux__)
#include <sched.h>
#include <pthread.h>
#endif
using namespace Workers;
using namespace std::chrono_literals;
#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " << #x << '\n'; std::abort(); } } while(false)
template<class T> auto settle(Request<T>& task) {
    CHECK(task);
    CHECK(task.wait_until(std::chrono::steady_clock::now()+3s));
    return task.take_result();
}
struct CustomLease final : LocalExecutionLease {
    explicit CustomLease(bool supported, bool inherited = false) : supported(supported), inherited(inherited) {}
    bool supported, inherited;
    ThreadType thread_type() const noexcept override {return ThreadType::pooled;}
    bool supports_scheduling() const noexcept override {return supported;}
    Status start() override {return {};}
    Status stop() override {return {};}
    Status enqueue(std::packaged_task<void()> t) override {t(); return {};}
    Status enqueue_with_options(const SchedulingOptions& options, std::packaged_task<void()> t) override {
        if (inherited) return LocalExecutionLease::enqueue_with_options(options, std::move(t));
        CHECK(options.priority==Priority::high && options.routing_key==7 && !options.strict_routing);
        t(); return {};
    }
};
struct CustomFactory final : ExecutionFactory {
    bool supported{}, inherited{};
    Status validate(const execution::ContextSpec&) override {return {};}
    lease_provision_t provision(const execution::ContextSpec&) override {
        return std::unique_ptr<ExecutionLease>(std::make_unique<CustomLease>(supported, inherited));
    }
};
void custom_backend() {
    using execution::Runtime;
    using execution::WorkerPlan;
    CustomFactory factory;
    Components components; components.host_factory=borrow(factory);
    Runtime r(std::move(components));
    auto old=r.create_worker(WorkerPlan::local(r.root())).value(); CHECK(r.start(old));
    CHECK(r.push({.worker=old,.priority=Priority::high},[]{std::abort();}).status().code==ErrorCode::unsupported_feature);
    CHECK(r.push({.priority=Priority::high},[]{std::abort();}).status().code==ErrorCode::worker_unavailable);
    CHECK(!r.push({.worker=old,.priority=static_cast<Priority>(99)},[]{std::abort();}));
    CHECK(!r.push({.worker=old,.affinity={0,0}},[]{std::abort();}));
    CHECK(!r.try_get_worker({.affinity={0,0}}));
    execution::ContextSpec mismatch; mismatch.affinity={0};
    auto c=r.create_context(r.root(),mismatch).value(); CHECK(r.start(c).code==ErrorCode::component_error);
    execution::ContextSpec invalid; invalid.affinity={0,0};
    CHECK(r.create_context(r.root(),invalid).status().code==ErrorCode::invalid_configuration);
    invalid.lanes=2; CHECK(r.create_context(r.root(),invalid).status().code==ErrorCode::invalid_configuration);
    invalid.affinity={0}; invalid.placement=Placement::process_group; invalid.executable="unused";
    CHECK(r.create_context(r.root(),invalid).status().code==ErrorCode::unsupported_feature);
    factory.supported=true;
    auto newer=r.create_worker(WorkerPlan::local(r.root())).value(); CHECK(r.start(newer));
    auto task=r.push({.priority=Priority::high,.routing_key=7,.strict_routing=false},[]{return 9;});
    CHECK(task); CHECK(*settle(*task)==9);
    factory.inherited=true;
    auto rejecting=r.create_worker(WorkerPlan::local(r.root())).value(); CHECK(r.start(rejecting));
    CHECK(r.push({.worker=rejecting,.priority=Priority::high},[]{std::abort();}).status().code==ErrorCode::unsupported_feature);
    CHECK(r.close());
}
#if defined(__linux__)
std::vector<std::size_t> allowed_cpus() {
    cpu_set_t allowed; CPU_ZERO(&allowed);
    CHECK(sched_getaffinity(0,sizeof(allowed),&allowed)==0);
    std::vector<std::size_t> cpus;
    for (std::size_t i=0;i<CPU_SETSIZE && cpus.size()<2;++i) if(CPU_ISSET(i,&allowed)) cpus.push_back(i);
    CHECK(!cpus.empty()); return cpus;
}
void check_pin(std::size_t cpu) {
    cpu_set_t set; CPU_ZERO(&set);
    CHECK(pthread_getaffinity_np(pthread_self(),sizeof(set),&set)==0);
    CHECK(CPU_COUNT(&set)==1 && CPU_ISSET(cpu,&set));
    CHECK(sched_getcpu()==static_cast<int>(cpu));
}
void affinity() {
    auto cpus=allowed_cpus();
    {
        ThreadPool pool({.thread_count=cpus.size(),.affinity=cpus});
        for (std::size_t i=0;i<cpus.size();++i)
            CHECK(pool.push({.routing_key=i},[&,i]{check_pin(cpus[i]);}));
        CHECK(pool.drain());
    }
    for (auto list : {std::vector<std::size_t>{cpus[0],cpus[0]}, std::vector<std::size_t>{CPU_SETSIZE}}) {
        bool failed=false;
        try { ThreadPool bad({.thread_count=2,.affinity=list}); }
        catch (const std::invalid_argument&) { failed=true; }
        CHECK(failed);
    }
    // An actual disallowed CPU exercises affinity failure after thread start.
    cpu_set_t allowed; CHECK(sched_getaffinity(0,sizeof(allowed),&allowed)==0);
    for (std::size_t i=0;i<CPU_SETSIZE;++i) if (!CPU_ISSET(i,&allowed)) {
        // A taskset-restricted caller can sometimes widen its own mask.
        // Probe on a disposable thread before treating the CPU as unavailable.
        bool unavailable=false;
        std::jthread probe([&]{
            cpu_set_t wanted; CPU_ZERO(&wanted); CPU_SET(i,&wanted);
            unavailable=pthread_setaffinity_np(pthread_self(),sizeof(wanted),&wanted)!=0;
        });
        probe.join();
        if (!unavailable) continue;
        bool failed=false;
        try { ThreadPool bad({.thread_count=2,.affinity={cpus[0],i}}); }
        catch (const std::runtime_error&) { failed=true; }
        CHECK(failed); break;
    }
    CHECK(start({.lanes=cpus.size(),.affinity=cpus}));
    CHECK(try_get_worker({.affinity=cpus}));
    auto worker=try_get_worker({.affinity=cpus});
    CHECK(!try_get_worker({.affinity={CPU_SETSIZE}}));
    CHECK(!try_get_worker({.affinity={cpus[0],cpus[0]}}));
    CHECK(worker.push({.affinity={CPU_SETSIZE}},[]{std::abort();}).status().code==ErrorCode::worker_unavailable);
    CHECK(push({.affinity={CPU_SETSIZE}},[]{std::abort();}).status().code==ErrorCode::worker_unavailable);
    for (std::size_t i=0;i<cpus.size();++i) {
        auto task=push({.routing_key=i,.affinity=cpus},[&,i]{check_pin(cpus[i]);});
        CHECK(settle(task));
    }
    CHECK(stop());
    CHECK(start());
    CHECK(!try_get_worker({.affinity=cpus}));
    CHECK(stop());
}
#endif
int main(int argc, char**) {
#if defined(__linux__)
    if (argc>1) {
        auto cpus=allowed_cpus();
        auto task=push({.routing_key=0,.affinity=cpus},[&]{check_pin(cpus[0]);});
        CHECK(settle(task)); CHECK(try_get_worker({.lanes=cpus.size(),.affinity=cpus}));
        CHECK(stop()); return 0;
    }
#endif
    // One blocked lane makes queue ordering deterministic, including FIFO ties.
    ThreadPool pool({.thread_count=1});
    std::latch entered(1), release(1);
    CHECK(pool.push([&]{ entered.count_down(); release.wait(); }));
    entered.wait();
    std::vector<int> order;
    CHECK(pool.push({.priority=Priority::low}, [&]{order.push_back(1);}));
    CHECK(pool.push([&]{order.push_back(2);}));
    CHECK(pool.push({.priority=Priority::high}, [&]{order.push_back(3);}));
    CHECK(pool.push({.priority=Priority::high}, [&]{order.push_back(4);}));
    CHECK(!pool.push({.priority=static_cast<Priority>(99)}, []{std::abort();}));
    CHECK(!pool.push({.worker=pool.try_get_worker(0),.routing_key=1}, []{std::abort();}));
    release.count_down(); CHECK(pool.drain());
    CHECK((order==std::vector<int>{3,4,2,1}));
    Queue::BlockingQueue<int> queue;
    CHECK(queue.push(2)); CHECK(queue.push(3));
    int item{}; CHECK(queue.try_pop(item) && item==2); CHECK(queue.try_pop(item) && item==3);
    queue.close(); CHECK(!queue.push(1));
    CHECK(!queue.push_ordered(1,std::less<>{}));
    // Both facade paths use the same priority ordering, with no extra queue.
    CHECK(start({.max_outstanding=5}));
    auto single=try_get_worker(); CHECK(single);
    std::latch started(1), go(1);
    auto block=push([&]{started.count_down();go.wait();}); CHECK(block); started.wait();
    order.clear();
    auto low=push({.priority=Priority::low},[&]{order.push_back(1);}); CHECK(low);
    auto normal=single.push([&]{order.push_back(2);}); CHECK(normal);
    auto high=single.push({.priority=Priority::high},[&]{order.push_back(3);}); CHECK(high);
    auto high2=push({.priority=Priority::high},[&]{order.push_back(4);}); CHECK(high2);
    CHECK(push({.priority=Priority::high},[]{std::abort();}).status().code==ErrorCode::resource_exhausted);
    go.count_down(); CHECK(stop());
    CHECK((order==std::vector<int>{3,4,2,1}));
    CHECK(start({.lanes=2}));
    auto worker=try_get_worker({.lanes=2}); CHECK(worker);
    std::array<std::size_t, 4> lanes{};
    for (std::size_t i=0;i<lanes.size();++i) {
        auto task=worker.push({.routing_key=7}, [&,i]{lanes[i]=Worker::current_worker_id().value();});
        CHECK(task);
        (void)task.wait_until(std::chrono::steady_clock::now()+2s);
        CHECK(task.take_result());
    }
    CHECK((lanes==std::array<std::size_t,4>{1,1,1,1}));
    // A preferred key may be stolen after another lane completes work.
    std::latch lane0_entered(1), lane0_release(1);
    auto hold=worker.push({.routing_key=0},[&]{lane0_entered.count_down();lane0_release.wait();}); CHECK(hold); lane0_entered.wait();
    auto preferred=worker.push({.routing_key=0,.strict_routing=false},[]{return Worker::current_worker_id().value();}); CHECK(preferred);
    auto other=worker.push({.routing_key=1},[]{}); CHECK(settle(other));
    CHECK(*settle(preferred)==1);
    auto strict=worker.push({.routing_key=0},[]{return Worker::current_worker_id().value();}); CHECK(strict);
    auto kick=worker.push({.routing_key=1},[]{}); CHECK(settle(kick));
    lane0_release.count_down(); CHECK(*settle(strict)==0);
    CHECK(stop());
    CHECK(!push({.priority=static_cast<Priority>(99)},[]{std::abort();}));
    CHECK(!push({.affinity={0,0}},[]{std::abort();}));
    // Runtime selection must not prefer a saturated context to an eligible one.
    CHECK(start({.max_outstanding=1}));
    auto second=create_worker({.max_outstanding=1}); CHECK(second);
    std::latch blocked(1), unblock(1);
    auto first=push([&]{blocked.count_down();unblock.wait();}); CHECK(first); blocked.wait();
    auto next=push([]{return 11;}); CHECK(*settle(next)==11);
    unblock.count_down(); CHECK(settle(first)); CHECK(stop());
    custom_backend();
    // Defensive backend admission status without a running pool, and full
    // backend queue, are exercised through the real HostLease.
    execution::ContextSpec bounded; bounded.max_outstanding=1;
    execution::detail::HostLease lease(bounded);
    SchedulingOptions priority{Priority::high};
    CHECK(lease.enqueue_with_options(priority,std::packaged_task<void()>([]{})).code==ErrorCode::invalid_state);
    CHECK(lease.start());
    std::latch backend_entered(1), backend_release(1);
    CHECK(lease.enqueue_with_options(priority,std::packaged_task<void()>([&]{backend_entered.count_down();backend_release.wait();}))); backend_entered.wait();
    CHECK(lease.enqueue_with_options(priority,std::packaged_task<void()>([]{std::abort();})).code==ErrorCode::resource_exhausted);
    backend_release.count_down(); CHECK(lease.stop());
#if defined(__linux__)
    affinity();
#endif
}
