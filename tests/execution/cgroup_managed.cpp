#include <Workers/Workers.hpp>
#include <cstdlib>
#include <iostream>
#include <type_traits>
#if WORKERS_ENABLE_PROCESS_RUNTIME
#include <chrono>
#include <filesystem>
#include <fstream>
#include <thread>
#include <unistd.h>
#endif
using namespace Workers;
#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " << #x << '\n'; std::abort(); } } while(false)
#if WORKERS_ENABLE_PROCESS_RUNTIME
namespace fs = std::filesystem;
using namespace std::chrono_literals;
struct Scratch {
    fs::path path;
    Scratch() { char name[]="/tmp/workers-managed-cgroup-XXXXXX"; CHECK(::mkdtemp(name)); path=name; }
    ~Scratch() { fs::remove_all(path); }
};
static std::string read(const fs::path& path) {
    std::ifstream in(path); CHECK(in);
    return {std::istreambuf_iterator<char>(in), {}};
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
static int kernel() {
    const char* root=std::getenv("WORKERS_TEST_MANAGED_CGROUP_PARENT");
    if (!root) {
        std::cout << "UNQUALIFIED: requires a writable delegated non-root cgroup v2 parent with memory, cpu and pids already enabled.\n";
        return 77;
    }
    const auto original=read("/proc/self/cgroup");
    const auto original_controllers=read(fs::path(root)/"cgroup.subtree_control");
    const auto name="workers_managed_"+std::to_string(::getpid());
    const auto native=fs::path(root)/name;
    CHECK(!fs::exists(native));
    CgroupCreateOptions top{.delegated_path=root,.name=name,.maximum_memory_bytes=128*1024*1024,
        .maximum_processes=3,.cpu_quota_us=200000,.allow_children=true};
    auto parent=create_cgroup(top); CHECK(parent);
    CHECK(read(native/"memory.max")=="134217728\n");
    CHECK(read(native/"cpu.max")=="200000 100000\n");
    CHECK(read(native/"pids.max")=="3\n");
    CHECK(read(native/"cgroup.procs").empty());
    CHECK(create_worker({.placement=Placement::child,.cgroup=parent}, [] {}).status().code==ErrorCode::invalid_configuration);
    auto changed=top; changed.cpu_quota_us=100000;
    CHECK(create_cgroup(changed).status().code==ErrorCode::busy);
    auto alias=create_cgroup(top); CHECK(alias);
    CHECK(open_cgroup({.path=native.string(),.maximum_memory_bytes=128*1024*1024}).status().code==ErrorCode::busy);
    CgroupCreateOptions leaf_opts{.parent=parent,.name="processing",.maximum_memory_bytes=64*1024*1024,.cpu_quota_us=100000};
    auto leaf=create_cgroup(leaf_opts); CHECK(leaf);
    CHECK(parent.remove().code==ErrorCode::busy);
    CHECK(create_cgroup({.parent=leaf,.name="invalid",.cpu_quota_us=100000}).status().code==ErrorCode::invalid_configuration);
    CHECK(create_cgroup({.delegated_path=native.string(),.name="bypass",.cpu_quota_us=100000}).status().code==ErrorCode::invalid_configuration);
    auto messaging=create_cgroup({.parent=parent,.name="messaging",.cpu_quota_us=100000}); CHECK(messaging);
    CHECK(read(native/"processing"/"memory.max")=="67108864\n");
    CHECK(read(native/"messaging"/"cpu.max")=="100000 100000\n");
    // Dropping all copies must not delete an owned group; reacquire by the same creation options.
    leaf={}; CHECK(fs::exists(native/"processing")); leaf=create_cgroup(leaf_opts); CHECK(leaf);
    Scratch tmp;
    auto worker=create_worker({.placement=Placement::process_group,.processes=2,.cgroup=leaf}, [](const fs::path& dir) {
        std::ofstream out(dir/std::to_string(::getpid())); out << read("/proc/self/cgroup"); CHECK(out);
        while (!fs::exists(dir/"finish")) std::this_thread::sleep_for(1ms);
    },tmp.path); CHECK(worker);
    // Migration can exceed pids.max; the ancestor's aggregate task count
    // must be checked before releasing any of the second group's bodies.
    auto excess=create_worker({.placement=Placement::process_group,.processes=2,.cgroup=messaging}, [](const fs::path& dir) {
        std::ofstream(dir/"unexpected");
    },tmp.path);
    CHECK(!excess && excess.status().code==ErrorCode::policy_verification_failed);
    CHECK(!fs::exists(tmp.path/"unexpected"));
    std::ofstream(tmp.path/"finish"); await(worker);
    CHECK(worker.stop()); CHECK(leaf.remove().code==ErrorCode::busy); CHECK(worker.remove());
    std::size_t count=0;
    for (const auto& entry:fs::directory_iterator(tmp.path)) {
        if (entry.path().filename()=="finish") continue;
        CHECK(read(entry.path()).ends_with("/"+name+"/processing\n")); ++count;
    }
    CHECK(count==2);
    auto leaf_copy=leaf; CHECK(leaf.remove()); CHECK(!leaf_copy && leaf_copy.status().code==ErrorCode::stale_handle);
    CHECK(!fs::exists(native/"processing")); CHECK(fs::exists(native/"messaging"));
    CHECK(parent.remove().code==ErrorCode::busy); CHECK(messaging.remove());
    // Unknown children are not recursively removed, even if empty.
    CHECK(fs::create_directory(native/"unknown"));
    CHECK(create_cgroup({.parent=parent,.name="unknown",.cpu_quota_us=100000}).status().code==ErrorCode::busy);
    CHECK(parent.remove().code==ErrorCode::busy);
    CHECK(fs::exists(native/"unknown")); CHECK(fs::remove(native/"unknown"));
    CHECK(parent.remove()); CHECK(!alias); CHECK(!fs::exists(native));
    CHECK(read("/proc/self/cgroup")==original);
    CHECK(read(fs::path(root)/"cgroup.subtree_control")==original_controllers);
    CHECK(stop());
    std::cout << "Managed hierarchy, two child bodies, independent lifetime, unknown-child rejection and native cleanup verified.\n";
    return 0;
}
#endif
int main(int argc,char**) {
#if WORKERS_ENABLE_PROCESS_RUNTIME
    if (argc>1) return kernel();
    Scratch tmp;
    auto invalid=create_cgroup({.delegated_path=tmp.path.string(),.name="../escape",.cpu_quota_us=100000});
    CHECK(invalid.specified() && !invalid && invalid.status().code==ErrorCode::invalid_configuration);
    CHECK(create_cgroup({.delegated_path=tmp.path.string(),.name="group"}).status().code==ErrorCode::invalid_configuration);
    CHECK(create_cgroup({.delegated_path=tmp.path.string(),.name="group",.maximum_memory_bytes=1}).status().code==ErrorCode::invalid_configuration);
    CHECK(create_cgroup({.delegated_path=tmp.path.string(),.name="group",.cpu_quota_us=1}).status().code==ErrorCode::invalid_configuration);
    CHECK(create_cgroup({.delegated_path=tmp.path.string(),.name="group",.maximum_memory_bytes=4096,.mode=CgroupMode::threaded}).status().code==ErrorCode::invalid_configuration);
    CHECK(create_cgroup({.delegated_path=tmp.path.string(),.name="group",.maximum_processes=2,.mode=CgroupMode::threaded}).status().code==ErrorCode::invalid_configuration);
    CHECK(create_cgroup({.delegated_path=tmp.path.string(),.name="group",.cpu_quota_us=100000,.mode=CgroupMode::threaded}).status().code==ErrorCode::policy_verification_failed);
    auto fake=create_cgroup({.delegated_path=tmp.path.string(),.name="group",.cpu_quota_us=100000});
    CHECK(fake.specified() && !fake && fake.status().code==ErrorCode::policy_verification_failed);
    CHECK(!fs::exists(tmp.path/"group"));
    CHECK(create_cgroup({.parent=fake,.name="child",.cpu_quota_us=100000}).status().code==fake.status().code);
    CHECK(create_cgroup({.delegated_path=tmp.path.string(),.parent=fake,.name="child",.cpu_quota_us=100000}).status().code==ErrorCode::invalid_configuration);
    CHECK(create_cgroup({.name="child",.cpu_quota_us=100000}).status().code==ErrorCode::invalid_configuration);
    CHECK(create_cgroup({.delegated_path="/",.name="workers_no_root_takeover",.cpu_quota_us=100000}).status().code==ErrorCode::policy_verification_failed);
#else
    (void)argc;
    auto fake=create_cgroup({.delegated_path="/tmp",.name="group",.cpu_quota_us=100000});
    CHECK(fake.specified() && !fake && fake.status().code==ErrorCode::unsupported_feature);
#endif
    bool ran=false;
    auto rejected=create_worker({.cgroup=fake}, [&] { ran=true; });
    CHECK(!rejected && rejected.status().code==fake.status().code && !ran);
    auto ordinary=create_worker({}, [] {}); CHECK(ordinary); CHECK(ordinary.stop()); CHECK(ordinary.remove()); CHECK(stop());
    std::cout << "Managed creation rejection, failed-handle propagation and ordinary execution verified.\n";
}
