#include <Workers/Workers.hpp>
#include <cstdlib>
#include <iostream>
#include <atomic>
#include <array>
#include <set>
#include <thread>
#include "../../src/execution/host_lane_startup.hpp"
#if WORKERS_ENABLE_PROCESS_RUNTIME
#include <chrono>
#include <filesystem>
#include <fstream>
#include <unistd.h>
#include "../../src/process/body_cgroup.hpp"
#endif
using namespace Workers;
#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " << #x << '\n'; std::abort(); } } while(false)
#if WORKERS_ENABLE_PROCESS_RUNTIME
namespace fs = std::filesystem;
using namespace std::chrono_literals;
static std::string read(const fs::path& path) {
    std::ifstream in(path); CHECK(in);
    return {std::istreambuf_iterator<char>(in), {}};
}
static std::string membership() { return read("/proc/thread-self/cgroup"); }
static std::set<pid_t> members(const fs::path& path) {
    std::ifstream in(path); CHECK(in); std::set<pid_t> ids; pid_t id;
    while (in >> id) ids.insert(id);
    return ids;
}
static int kernel() {
    const char* path=std::getenv("WORKERS_TEST_THREADED_CGROUP");
    const char* quota=std::getenv("WORKERS_TEST_THREADED_CPU_QUOTA_US");
    if (!path || !quota) {
        std::cout << "UNQUALIFIED: requires a writable threaded leaf in the calling process's threaded domain, with cpu.max configured.\n";
        return 77;
    }
    // Optional real managed hierarchy, under an already threaded delegated parent.
    if (const char* parent=std::getenv("WORKERS_TEST_MANAGED_THREADED_PARENT")) {
        const auto name="workers_threaded_"+std::to_string(::getpid());
        auto branch=create_cgroup({.delegated_path=parent,.name=name,.cpu_quota_us=std::stoull(quota),.allow_children=true,.mode=CgroupMode::threaded}); CHECK(branch);
        auto leaf=create_cgroup({.parent=branch,.name="lanes",.cpu_quota_us=std::stoull(quota),.mode=CgroupMode::threaded}); CHECK(leaf);
        CHECK(branch.remove().code==ErrorCode::busy);
        auto pool=create_worker({.lanes=2,.cgroup=leaf}); CHECK(pool);
        auto task=pool.push([] { return ::gettid(); }); CHECK(task && task.wait_until(std::chrono::steady_clock::now()+3s));
        auto id=task.take_result(); CHECK(id && members(fs::path(parent)/name/"lanes"/"cgroup.threads").contains(*id));
        CHECK(pool.stop()); CHECK(pool.remove()); CHECK(leaf.remove()); CHECK(branch.remove()); CHECK(stop());
        return 0;
    }
    const auto original=membership();
    const auto native=fs::path(path);
    const auto before=members(native/"cgroup.threads");
    CHECK(!before.contains(::gettid())); // caller must start outside the target leaf
    auto group=open_cgroup({.path=path,.cpu_quota_us=std::stoull(quota),.mode=CgroupMode::threaded}); CHECK(group);
    // No migration is attempted: the caller is the process leader, not a lane.
    { Workers::process::detail::BodyCgroup probe;
      CHECK(probe.pin({.path=path,.cpu_quota_us=std::stoull(quota),.mode=CgroupMode::threaded},1));
      pid_t tid{}; CHECK(probe.attach_current_thread(tid).code==Workers::process::ErrorCode::policy_verification_failed);
      CHECK(tid==::getpid());
      CHECK(probe.verify_threads({}).code==Workers::process::ErrorCode::policy_verification_failed); }
    auto wrong=open_cgroup({.path=path,.cpu_quota_us=std::stoull(quota)}); CHECK(!wrong);
    // Keep an application thread alive so the validation precedence is also
    // exercised in a native build, not only with TSan's helper thread.
    {
        std::jthread live([](std::stop_token token) { while (!token.stop_requested()) std::this_thread::sleep_for(1ms); });
        CHECK(create_worker({.placement=Placement::child,.cgroup=group}, [] { std::abort(); }).status().code==ErrorCode::invalid_configuration);
        CHECK(create_worker({.placement=Placement::process_group,.processes=2,.cgroup=group}, [] { std::abort(); }).status().code==ErrorCode::invalid_configuration);
        CHECK(create_worker({.placement=Placement::child}, [] { std::abort(); }).status().code==ErrorCode::unsupported_feature);
    }
    std::atomic<pid_t> dispatcher_tid{};
    auto dispatcher=create_worker({.cgroup=group}, [&](std::stop_token token) {
        dispatcher_tid.store(::gettid());
        while (!token.stop_requested()) std::this_thread::sleep_for(1ms);
    }); CHECK(dispatcher);
    auto pool=create_worker({.lanes=3,.cgroup=group}); CHECK(pool);
    auto sender=create_worker({.cgroup=group}, [] {}); CHECK(sender);
    CHECK(!try_get_worker({.placement=Placement::host}));
    CHECK(!push([] { std::abort(); }));
    std::set<pid_t> lanes;
    for (std::size_t i=0;i<3;++i) {
        auto task=pool.push({.routing_key=i}, [] { return std::pair{::gettid(), membership()}; });
        CHECK(task && task.wait_until(std::chrono::steady_clock::now()+3s));
        auto result=task.take_result(); CHECK(result);
        CHECK(result->second!=original); CHECK(lanes.insert(result->first).second);
        CHECK(members(native/"cgroup.threads").contains(result->first));
    }
    const auto until=std::chrono::steady_clock::now()+3s;
    while (!dispatcher_tid.load() && std::chrono::steady_clock::now()<until) std::this_thread::sleep_for(1ms);
    CHECK(dispatcher_tid.load() && !lanes.contains(dispatcher_tid.load()));
    CHECK(members(native/"cgroup.threads").contains(dispatcher_tid.load()));
    CHECK(membership()==original); CHECK(group.remove().code==ErrorCode::busy);
    CHECK(dispatcher.stop()); CHECK(dispatcher.remove());
    CHECK(!members(native/"cgroup.threads").contains(dispatcher_tid.load()));
    CHECK(group.remove().code==ErrorCode::busy);
    CHECK(pool.stop()); CHECK(group.remove().code==ErrorCode::busy); CHECK(pool.start());
    auto restarted=pool.push([] { return ::gettid(); }); CHECK(restarted && restarted.wait_until(std::chrono::steady_clock::now()+3s));
    auto id=restarted.take_result(); CHECK(id && members(native/"cgroup.threads").contains(*id));
    CHECK(pool.stop()); CHECK(pool.remove()); CHECK(sender.stop()); CHECK(sender.remove());
    CHECK(group.remove()); CHECK(members(native/"cgroup.threads")==before); CHECK(membership()==original); CHECK(stop());
    std::cout << "Heterogeneous host workers, strict lane membership, independent retirement and restart verified.\n";
    return 0;
}
#endif
// The actual startup helper is exercised without pretending to have a
// writable kernel cgroup. Verify strict lane routing and both failure paths.
static void lane_startup() {
    using execution::detail::start_host_lanes;
    std::array<std::thread::id,3> ids{};
    std::size_t initialized=0;
    auto initialize=[&](std::size_t i) -> Status {
        CHECK(Worker::current_worker_id()==i);
        ids[i]=std::this_thread::get_id(); ++initialized; return {};
    };
    auto pool=start_host_lanes({.enable_steal=true,.thread_count=3,.max_outstanding=1},initialize,[&]() -> Status {
        CHECK(initialized==3);
        CHECK((std::set<std::thread::id>(ids.begin(),ids.end()).size()==3));
        return {};
    });
    CHECK(pool); CHECK((*pool)->push([] {})); CHECK((*pool)->drain());
    initialized=0;
    auto denied=start_host_lanes({.thread_count=3},[&](std::size_t i) -> Status {
        if (i==1) return {ErrorCode::policy_verification_failed,Phase::startup};
        return initialize(i);
    }, []() -> Status { std::abort(); });
    CHECK(!denied && denied.status().code==ErrorCode::policy_verification_failed && initialized==1);
    initialized=0;
    auto changed=start_host_lanes({.thread_count=3},initialize,[]() -> Status {
        return {ErrorCode::policy_verification_failed,Phase::startup};
    });
    CHECK(!changed && changed.status().code==ErrorCode::policy_verification_failed && initialized==3);
}
int main(int argc,char**) {
    lane_startup();
#if WORKERS_ENABLE_PROCESS_RUNTIME
    if (argc>1) return kernel();
    auto bad=open_cgroup({.path="/tmp",.maximum_memory_bytes=4096,.cpu_quota_us=100000,.mode=CgroupMode::threaded});
    CHECK(bad.status().code==ErrorCode::invalid_configuration);
    auto invalid=open_cgroup({.path="/tmp",.cpu_quota_us=100000,.mode=static_cast<CgroupMode>(99)});
    CHECK(invalid.status().code==ErrorCode::invalid_configuration);
    auto fake=open_cgroup({.path="/tmp",.cpu_quota_us=100000,.mode=CgroupMode::threaded});
    CHECK(fake.status().code==ErrorCode::policy_verification_failed);
    {
        // Negative-handle precedence is testable even without a delegated cgroup.
        std::jthread live([](std::stop_token token) { while (!token.stop_requested()) std::this_thread::sleep_for(1ms); });
        CHECK(create_worker({.placement=Placement::child,.cgroup=fake}, [] { std::abort(); }).status().code==fake.status().code);
        CHECK(create_worker({.placement=Placement::child}, [] { std::abort(); }).status().code==ErrorCode::unsupported_feature);
    }
#else
    (void)argc;
    auto fake=open_cgroup({.path="/tmp",.cpu_quota_us=100000,.mode=CgroupMode::threaded});
    CHECK(fake.status().code==ErrorCode::unsupported_feature);
#endif
    CHECK(create_worker({.lanes=3,.cgroup=fake}).status().code==fake.status().code);
    std::atomic<bool> ran=false;
    CHECK(create_worker({.cgroup=fake}, [&] { ran=true; }).status().code==fake.status().code && !ran);
    auto normal=create_worker({}, [&] { ran=true; }); CHECK(normal); CHECK(normal.stop()); CHECK(ran); CHECK(normal.remove()); CHECK(stop());
}
