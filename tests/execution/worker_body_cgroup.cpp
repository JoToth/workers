#include <Workers/Workers.hpp>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <thread>
#include <sys/syscall.h>
#include <unistd.h>
using namespace Workers;
using namespace std::chrono_literals;
namespace fs = std::filesystem;
#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " << #x << '\n'; std::abort(); } } while(false)
struct Scratch {
    fs::path path;
    Scratch() { char name[]="/tmp/workers-cgroup-body-XXXXXX"; CHECK(::mkdtemp(name)); path=name; }
    ~Scratch() { fs::remove_all(path); }
};
static std::string read(const fs::path& path) {
    std::ifstream in(path); CHECK(in);
    return {std::istreambuf_iterator<char>(in), {}};
}
static std::set<long> members(const fs::path& path) {
    std::ifstream in(path); CHECK(in); std::set<long> result; long id;
    while (in >> id) result.insert(id);
    return result;
}
static void await(const WorkerHandle& worker) {
    const auto until=std::chrono::steady_clock::now()+3s;
    while (std::chrono::steady_clock::now()<until) {
        auto r=worker.body_result(); CHECK(r);
        if (*r) { CHECK(**r); return; }
        std::this_thread::sleep_for(1ms);
    }
    CHECK(false);
}
static void mark(const fs::path& path) { std::ofstream out(path); out << ::getpid(); CHECK(out); }
static int negative() {
    Scratch tmp;
    const auto marker=tmp.path/"body-ran";
    const auto original=read("/proc/self/cgroup");
    auto plain=create_worker({.placement=Placement::child}, [] {});
    CHECK(plain); await(plain); CHECK(plain.stop()); CHECK(plain.remove());
    // A fake control tree must never be treated as a kernel resource boundary.
    std::ofstream(tmp.path/"cgroup.type") << "domain\n";
    std::ofstream(tmp.path/"memory.max") << "67108864\n";
    std::ofstream(tmp.path/"cgroup.procs") << "unchanged\n";
    CgroupOptions config{.path=tmp.path.string(),.maximum_memory_bytes=67108864};
    auto bad=open_cgroup(config);
    CHECK(bad.specified() && !bad && bad.status().code==ErrorCode::policy_verification_failed);
    auto copy=bad;
    WorkerOptions opts{.placement=Placement::process_group,.processes=2,.cgroup=copy};
    CHECK(create_worker(opts, mark, marker).status().code==bad.status().code);
    CHECK(read(tmp.path/"cgroup.procs")=="unchanged\n");
    config.path=(tmp.path/"missing").string();
    CHECK(open_cgroup(config).status().code==ErrorCode::policy_verification_failed);
    config.path="relative";
    CHECK(open_cgroup(config).status().code==ErrorCode::invalid_configuration);
    config.path=tmp.path.string(); config.maximum_memory_bytes.reset();
    CHECK(open_cgroup(config).status().code==ErrorCode::invalid_configuration);
    config.maximum_memory_bytes=67108864; config.maximum_processes=0;
    CHECK(open_cgroup(config).status().code==ErrorCode::invalid_configuration);
    opts.placement=Placement::host; opts.processes=1;
    CHECK(create_worker(opts, mark, marker).status().code==bad.status().code);
    opts.placement=Placement::child; opts.cgroup={}; opts.isolation=IsolationRequirement::required;
    CHECK(create_worker(opts, mark, marker).status().code==ErrorCode::unsupported_feature);
    CHECK(!fs::exists(marker)); CHECK(read("/proc/self/cgroup")==original);
    CHECK(stop());
    std::cout << "No workload on rejected cgroup requests; parent and fake controls unchanged.\n";
    return 0;
}
static void live_body(const fs::path& directory) {
    const auto pid=::getpid();
    std::jthread thread([&](std::stop_token token) {
        const auto tid=::syscall(SYS_gettid);
        const auto final=directory/std::to_string(pid);
        const auto staging=directory/(std::to_string(pid)+".tmp");
        { std::ofstream out(staging); out << pid << ' ' << tid << '\n'; CHECK(out); }
        fs::rename(staging, final);
        while (!token.stop_requested()) std::this_thread::sleep_for(1ms);
    });
    while (!fs::exists(directory/"finish")) std::this_thread::sleep_for(1ms);
}
static int kernel() {
    const char* path=std::getenv("WORKERS_TEST_BODY_CGROUP");
    const char* memory=std::getenv("WORKERS_TEST_BODY_MEMORY_BYTES");
    const char* quota=std::getenv("WORKERS_TEST_BODY_CPU_QUOTA_US");
    if (!path || !memory || !quota) {
        std::cout << "UNQUALIFIED: requires an externally delegated non-root cgroup v2 domain with finite memory.max and cpu.max.\n";
        return 77;
    }
    const fs::path group(path);
    const auto original=read("/proc/self/cgroup");
    Scratch tmp; fs::create_directory(tmp.path/"a"); fs::create_directory(tmp.path/"b");
    auto handle=open_cgroup({.path=path,.maximum_memory_bytes=std::stoull(memory),.cpu_quota_us=std::stoull(quota)});
    CHECK(handle); auto copy=handle;
    {
        execution::Runtime runtime;
        auto context=runtime.create_context(runtime.root(), {.placement=Placement::child,.executable="/bin/true",.cgroup=handle});
        CHECK(context);
        CHECK(handle.remove().code==ErrorCode::busy);
        CHECK(runtime.remove(*context));
        CHECK(runtime.close());
    }
    auto incompatible=WorkerOptions{.placement=Placement::child,.isolation=IsolationRequirement::provider_managed,.cgroup=handle};
    CHECK(create_worker(incompatible, [] {std::abort();}).status().code==ErrorCode::unsupported_feature);
    CHECK(create_worker({.cgroup=handle}, [] {}).status().code==ErrorCode::invalid_configuration);
    CHECK(create_worker({.lanes=2,.cgroup=handle}).status().code==ErrorCode::invalid_configuration);
    WorkerOptions opts{.placement=Placement::process_group,.processes=2,.cgroup=copy};
    auto a=create_worker(opts, [handle](const fs::path& dir) {
        CHECK(handle.status().code==ErrorCode::stale_handle); live_body(dir);
    }, tmp.path/"a"); CHECK(a);
    CHECK(handle.remove().code==ErrorCode::busy);
    opts.placement=Placement::child; opts.processes=1;
    auto b=create_worker(opts, live_body, tmp.path/"b"); CHECK(b);
    CHECK(copy.remove().code==ErrorCode::busy);
    std::set<long> apids,bpids,tids;
    const auto until=std::chrono::steady_clock::now()+3s;
    while (std::chrono::steady_clock::now()<until) {
        for (auto [dir,pids]: {std::pair{tmp.path/"a", &apids}, std::pair{tmp.path/"b", &bpids}}) {
            for (const auto& entry: fs::directory_iterator(dir)) {
                if (entry.path().extension()==".tmp") continue;
                std::ifstream in(entry.path()); long pid,tid;
                if (in >> pid >> tid) { pids->insert(pid); tids.insert(tid); }
            }
        }
        if (apids.size()==2 && bpids.size()==1 && tids.size()==3) break;
        std::this_thread::sleep_for(1ms);
    }
    CHECK(apids.size()==2 && bpids.size()==1 && tids.size()==3);
    const auto procs=members(group/"cgroup.procs"), threads=members(group/"cgroup.threads");
    for (auto pid:apids) CHECK(procs.contains(pid));
    for (auto pid:bpids) CHECK(procs.contains(pid));
    for (auto tid:tids) CHECK(threads.contains(tid));
    CHECK(read("/proc/self/cgroup")==original);
    CHECK(read(group/"memory.max")==std::string(memory)+"\n");
    CHECK(read(group/"cpu.max")==std::string(quota)+" 100000\n");
    std::ofstream(tmp.path/"a"/"finish"); await(a); CHECK(a.stop()); CHECK(handle.remove().code==ErrorCode::busy); CHECK(a.remove());
    CHECK(fs::is_directory(group)); CHECK(members(group/"cgroup.procs").contains(*bpids.begin()));
    std::ofstream(tmp.path/"b"/"finish"); await(b); CHECK(b.stop()); CHECK(copy.remove().code==ErrorCode::busy); CHECK(b.remove());
    CHECK(fs::is_directory(group)); CHECK(copy.remove());
    CHECK(!handle && handle.specified() && handle.status().code==ErrorCode::stale_handle);
    CHECK(create_worker(opts, [] {}).status().code==ErrorCode::stale_handle);
    CHECK(fs::is_directory(group)); CHECK(stop());
    std::cout << "Verified three child PIDs and three additional TIDs in shared external cgroup; independent retirement.\n";
    return 0;
}
int main(int argc,char**) { return argc>1 ? kernel() : negative(); }
