#include <Workers/Workers.hpp>
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <iostream>
#include <thread>
#include <sched.h>
#include <filesystem>
#include <string_view>
using namespace Workers;
#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " << #x << '\n'; std::abort(); } } while(false)
using Mask = std::vector<std::size_t>;
static Mask actual() {
    cpu_set_t set; CHECK(sched_getaffinity(0, sizeof(set), &set)==0);
    Mask result; for (std::size_t i=0;i<CPU_SETSIZE;++i) if (CPU_ISSET(i,&set)) result.push_back(i);
    return result;
}
struct WarningHandler : syerror::TypedErrorHandlerDelegate<AffinityDiagnostic> {
    std::vector<AffinityWarning> warnings;
    void callback(AffinityDiagnostic& diagnostic) override { warnings.push_back(diagnostic.details); }
};
struct ThrowingHandler : syerror::TypedErrorHandlerDelegate<AffinityDiagnostic> {
    void callback(AffinityDiagnostic&) override { throw 1; }
};
#if WORKERS_ENABLE_PROCESS_RUNTIME
static void await_single_thread() {
    auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
    while (std::chrono::steady_clock::now()<deadline) {
        std::size_t count{}; for (const auto& entry : std::filesystem::directory_iterator("/proc/self/task")) { (void)entry; ++count; }
        if (count==1) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(false);
}
#endif
int main(int argc, char** argv) {
    const bool process_only = argc == 2 && std::string_view(argv[1]) == "process";
    CHECK(argc == 1 || process_only);
#if !WORKERS_ENABLE_PROCESS_RUNTIME
    CHECK(!process_only);
#endif
    auto inherited=actual(); CHECK(!inherited.empty());
    auto first=inherited.front(); Mask wanted{first}; if(inherited.size()>1) wanted.push_back(inherited.back());
    // Find a genuinely unavailable CPU (not just one excluded by taskset).
    std::size_t unavailable=CPU_SETSIZE;
    std::jthread probe([&]{
        for (std::size_t i=0;i<CPU_SETSIZE;++i) {
            if (std::find(inherited.begin(),inherited.end(),i)!=inherited.end()) continue;
            cpu_set_t set; CPU_ZERO(&set); CPU_SET(i,&set);
            if (sched_setaffinity(0,sizeof(set),&set)!=0) { unavailable=i; break; }
        }
    }); probe.join();
    CHECK(unavailable<CPU_SETSIZE);
    Mask partial=wanted; partial.push_back(unavailable);
#if WORKERS_ENABLE_PROCESS_RUNTIME
    if (process_only) {
    // No parent pool/thread may exist during a body fork.
    // Host-only affinity tests have no such precondition.
    await_single_thread();
    auto child=create_worker({.placement=Placement::child,.affinity=partial}, [wanted]{CHECK(actual()==wanted);});
    CHECK(child); CHECK(child.requested_affinity().value()==partial); CHECK(child.effective_affinity().value()==wanted);
    CHECK(child.affinity_report()->warnings.size()==1);
    auto until=std::chrono::steady_clock::now()+std::chrono::seconds(3);
    while (!child.body_result().value() && std::chrono::steady_clock::now()<until) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    CHECK(child.body_result().value() && bool(*child.body_result().value())); CHECK(child.stop()); CHECK(child.remove());
    auto group=create_worker({.placement=Placement::process_group,.processes=2,.affinity=partial},[wanted]{CHECK(actual()==wanted);});
    CHECK(group); CHECK(group.affinity_report()->members.size()==2); CHECK(group.affinity_report()->warnings.size()==2);
    until=std::chrono::steady_clock::now()+std::chrono::seconds(3);
    while (!group.body_result().value() && std::chrono::steady_clock::now()<until) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    CHECK(group.body_result().value() && bool(*group.body_result().value())); CHECK(group.stop()); CHECK(group.remove());
    CHECK(!create_worker({.placement=Placement::child,.affinity=partial,.strict_affinity=true},[]{std::abort();}));
    CHECK(!create_worker({.placement=Placement::process_group,.processes=2,.affinity={unavailable}},[]{std::abort();}));
    CHECK(stop());
    return 0;
    }
#endif
    auto handler=std::make_shared<WarningHandler>(); auto throwing=std::make_shared<ThrowingHandler>();
    Components components; components.error_handlers=std::make_shared<syerror::DelegateList>();
    CHECK(components.error_handlers->add(throwing)); CHECK(components.error_handlers->add(handler));
    CHECK(start({},std::move(components)));
    auto thread=create_thread({.affinity=partial},[wanted]{CHECK(actual()==wanted);}); CHECK(thread);
    CHECK(thread.requested_affinity().value()==partial); CHECK(thread.effective_affinity().value()==wanted);
    CHECK(thread.affinity_report()->warnings.size()==1); CHECK(handler->warnings.size()==1);
    CHECK(handler->warnings[0].excluded==Mask{unavailable}); CHECK(handler->warnings[0].effective==wanted);
    CHECK(thread.stop()); CHECK(thread.effective_affinity().value()==wanted); CHECK(thread.start()); CHECK(handler->warnings.size()==2);
    CHECK(thread.stop()); CHECK(thread.remove()); CHECK(!thread.affinity_report());
    CHECK(!create_thread({.affinity=partial,.strict_affinity=true},[]{std::abort();}));
    CHECK(!create_thread({.affinity={unavailable}},[]{std::abort();}));
    CHECK(!create_thread({.affinity={first,first}},[]{std::abort();}));
    auto worker=create_worker({.affinity=partial}); CHECK(worker); CHECK(worker.effective_affinity().value()==wanted);
    CHECK(!try_get_worker({.affinity=partial})); CHECK(!worker.push({.affinity=partial},[]{std::abort();}));
    auto task=worker.push([wanted]{CHECK(actual()==wanted);return 42;}); CHECK(task && task.wait_until(std::chrono::steady_clock::now()+std::chrono::seconds(3))); CHECK(*task.take_result()==42);
    CHECK(worker.stop()); CHECK(worker.remove());
    auto pool=create_pool({.lanes=wanted.size(),.affinity=wanted}); CHECK(pool);
    auto report=pool.affinity_report(); CHECK(report && report->members.size()==wanted.size());
    for (std::size_t i=0;i<wanted.size();++i) CHECK(report->members[i]==Mask{wanted[i]});
    CHECK(!create_pool({.lanes=2,.affinity={first,unavailable}}));
    CHECK(pool.stop()); CHECK(pool.remove()); CHECK(actual()==inherited); CHECK(stop());
}
