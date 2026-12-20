#include <Workers/Workers.hpp>
#include <cerrno>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <dlfcn.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string_view>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <new>
#include <utility>
using namespace Workers;
namespace fs=std::filesystem;
#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " << #x << '\n'; std::exit(1); } } while(false)
namespace {
thread_local int allocation_fault=0;
bool fail_control_stat=false, fail_affinity_stat=false;
const char* fail_parent_stat=nullptr;
const char* alias_path=nullptr;
struct statx alias_identity{};
int alias_hits=0;
bool fail_write=false, fail_remove=false, fail_member=false, unknown_controller=false;
int writes=0, removals=0;
int post_mkdir_fault=0;
int mkdir_error=0, mkdir_faults=0, remove_error=EBUSY;
}
// One-shot, current-thread-only allocation failure. Arguments are prepared
// before arming so the failure occurs inside the real library call.
void* operator new(std::size_t n) {
    const int fault=std::exchange(allocation_fault,0);
    if (fault==1) throw std::bad_alloc();
    if (fault==2) throw 42;
    if (auto* p=std::malloc(n?n:1)) return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p,std::size_t) noexcept { std::free(p); }
extern "C" ssize_t write(int fd, const void* data, size_t count) {
    using Write=ssize_t(*)(int,const void*,size_t);
    static auto real=reinterpret_cast<Write>(dlsym(RTLD_NEXT,"write"));
    if (!real) std::abort();
    if (fail_member) {
        char path[64], target[4096]; std::snprintf(path,sizeof(path),"/proc/self/fd/%d",fd);
        auto n=::readlink(path,target,sizeof(target));
        if(n>0 && std::string_view(target,n).ends_with("/cgroup.procs")) { fail_member=false; errno=EIO; return -1; }
    }
    if (fail_write && std::string_view(static_cast<const char*>(data),count)=="100000 100000") {
        fail_write=false; ++writes; errno=EIO; return -1;
    }
    return real(fd,data,count);
}
extern "C" ssize_t read(int fd, void* data, size_t count) {
    using Read=ssize_t(*)(int,void*,size_t);
    static auto real=reinterpret_cast<Read>(dlsym(RTLD_NEXT,"read"));
    if (!real) std::abort();
    if (unknown_controller && count>=8) {
        char path[64], target[4096]; std::snprintf(path,sizeof(path),"/proc/self/fd/%d",fd);
        auto n=::readlink(path,target,sizeof(target));
        if(n>0 && std::string_view(target,n).ends_with("/unknown/cgroup.subtree_control")) {
            unknown_controller=false;
            const char value[]="unknown\n";
            std::copy_n(value,8,static_cast<char*>(data)); return 8;
        }
    }
    return real(fd,data,count);
}
// Reject only the opened migration control's metadata, never fake a successful check.
extern "C" int statx(int fd,const char* path,int flags,unsigned mask,struct statx* info) noexcept {
    using Stat=int(*)(int,const char*,int,unsigned,struct statx*);
    static auto real=reinterpret_cast<Stat>(dlsym(RTLD_NEXT,"statx"));
    if (!real) std::abort();
    if ((fail_control_stat || fail_affinity_stat || fail_parent_stat) && path && !*path) {
        char link[64], target[4096]; std::snprintf(link,sizeof(link),"/proc/self/fd/%d",fd);
        auto n=::readlink(link,target,sizeof(target));
        if(n>0 && fail_parent_stat && std::string_view(target,n)==fail_parent_stat) {
            fail_parent_stat=nullptr; errno=EIO; return -1;
        }
        if(n>0 && fail_affinity_stat && std::string_view(target,n).ends_with("/external/cpuset.cpus.effective")) {
            fail_affinity_stat=false; errno=EIO; return -1;
        }
        if(n>0 && fail_control_stat && std::string_view(target,n).ends_with("/external/cgroup.procs")) {
            fail_control_stat=false; errno=EIO; return -1;
        }
    }
    const int result=real(fd,path,flags,mask,info);
    if (result==0 && alias_path && path) {
        bool match=std::string_view(path)==alias_path;
        if (!*path) {
            char link[64], target[4096]; std::snprintf(link,sizeof(link),"/proc/self/fd/%d",fd);
            const auto n=::readlink(link,target,sizeof(target));
            match=n>0 && std::string_view(target,n)==alias_path;
        }
        if (match) { info->stx_ino=alias_identity.stx_ino; info->stx_dev_major=alias_identity.stx_dev_major;
            info->stx_dev_minor=alias_identity.stx_dev_minor; ++alias_hits; }
    }
    return result;
}
extern "C" int mkdirat(int fd, const char* name, mode_t mode) noexcept {
    using Mkdir=int(*)(int,const char*,mode_t);
    static auto real=reinterpret_cast<Mkdir>(dlsym(RTLD_NEXT,"mkdirat"));
    if (!real) std::abort();
    if (mkdir_error && std::string_view(name)=="injected") {
        errno=mkdir_error; mkdir_error=0; ++mkdir_faults; return -1;
    }
    auto result=real(fd,name,mode);
    if (result==0 && post_mkdir_fault && std::string_view(name)=="postalloc") allocation_fault=std::exchange(post_mkdir_fault,0);
    return result;
}
extern "C" int unlinkat(int fd,const char* name,int flags) noexcept {
    using Unlink=int(*)(int,const char*,int);
    static auto real=reinterpret_cast<Unlink>(dlsym(RTLD_NEXT,"unlinkat"));
    if (!real) std::abort();
    if (fail_remove && flags==AT_REMOVEDIR && std::string_view(name)=="retry") {
        fail_remove=false; ++removals; errno=remove_error; return -1;
    }
    return real(fd,name,flags);
}
int main() {
    const char* root=std::getenv("WORKERS_TEST_MANAGED_CGROUP_PARENT");
    if (!root) { std::cout << "UNQUALIFIED: requires writable delegated cgroup v2 parent.\n"; return 77; }
    fail_parent_stat=root;
    auto denied_parent=create_cgroup({.delegated_path=root,.name="parent_stat_fault",.cpu_quota_us=100000});
    CHECK(!denied_parent && !fail_parent_stat && denied_parent.status().code==ErrorCode::policy_verification_failed);
    CHECK(!fs::exists(fs::path(root)/"parent_stat_fault"));
    const auto name="workers_rollback_"+std::to_string(::getpid());
    const auto native=fs::path(root)/name;
    auto parent=create_cgroup({.delegated_path=root,.name=name,.cpu_quota_us=200000,.allow_children=true}); CHECK(parent);
    // A native child not registered in Workers: the owned parent itself
    // is rejected as busy before the allocation under test.
    const auto external=native/"external";
    CHECK(::mkdir(external.c_str(),0755)==0);
    { std::ofstream quota(external/"cpu.max"); quota << "200000 100000"; quota.close(); CHECK(quota); }
    { auto baseline=open_cgroup({.path=external.string(),.cpu_quota_us=200000}); CHECK(baseline); CHECK(baseline.remove()); }
    // Emulate two verified mount aliases for the same owned inode. No
    // migration or write is performed while the identity mock is armed.
    CHECK(::statx(AT_FDCWD,native.c_str(),AT_SYMLINK_NOFOLLOW,STATX_INO,&alias_identity)==0);
    alias_path=external.c_str();
    auto duplicate=open_cgroup({.path=external.string(),.cpu_quota_us=200000});
    alias_path=nullptr;
    CHECK(alias_hits>=2 && !duplicate && duplicate.status().code==ErrorCode::busy);
    for (int fault : {1,2}) {
        CgroupOptions open_options{.path=external.string(),.cpu_quota_us=200000};
        allocation_fault=fault;
        auto opened=open_cgroup(std::move(open_options));
        CHECK(allocation_fault==0 && !opened && opened.status().code==(fault==1?ErrorCode::resource_exhausted:ErrorCode::component_error));
    }
    // If cpuset is not delegated, the file is absent already. Otherwise
    // inject a failed metadata query to exercise the same optional-report path.
    fail_affinity_stat=true;
    { auto no_affinity=open_cgroup({.path=external.string(),.cpu_quota_us=200000});
      fail_affinity_stat=false;
      CHECK(no_affinity && no_affinity.affinity_report().status().code==ErrorCode::unsupported_feature);
      CHECK(no_affinity.remove()); }
    fail_control_stat=true;
    auto control_rejected=open_cgroup({.path=external.string(),.cpu_quota_us=200000});
    CHECK(!control_rejected && !fail_control_stat && control_rejected.status().code==ErrorCode::policy_verification_failed);
    CHECK(::rmdir(external.c_str())==0);
    for (int fault : {1,2}) {
        const auto expected=fault==1?ErrorCode::resource_exhausted:ErrorCode::component_error;
        CgroupCreateOptions create_options{.parent=parent,.name="alloc",.cpu_quota_us=100000};
        allocation_fault=fault;
        auto created=create_cgroup(std::move(create_options));
        CHECK(allocation_fault==0 && !created && created.status().code==expected);
        CHECK(!fs::exists(native/"alloc"));
    }
    for (const auto& [native_error, expected] : {std::pair{ENOSPC,ErrorCode::resource_exhausted}, std::pair{EIO,ErrorCode::component_error}}) {
        mkdir_error=native_error;
        auto rejected=create_cgroup({.parent=parent,.name="injected",.cpu_quota_us=100000});
        CHECK(!rejected && rejected.status().code==expected && mkdir_error==0);
        CHECK(!fs::exists(native/"injected"));
    }
    CHECK(mkdir_faults==2);
    for (int fault : {1,2}) {
        post_mkdir_fault=fault;
        auto rejected=create_cgroup({.parent=parent,.name="postalloc",.cpu_quota_us=100000});
        CHECK(!rejected && rejected.status().code==(fault==1?ErrorCode::resource_exhausted:ErrorCode::component_error));
        CHECK(!post_mkdir_fault && !allocation_fault && !fs::exists(native/"postalloc"));
    }
    unknown_controller=true;
    auto unknown=create_cgroup({.parent=parent,.name="unknown",.cpu_quota_us=100000,.allow_children=true});
    CHECK(!unknown && !unknown_controller && unknown.status().code==ErrorCode::policy_verification_failed);
    CHECK(!fs::exists(native/"unknown"));
    fail_write=true;
    auto failed=create_cgroup({.parent=parent,.name="rollback",.cpu_quota_us=100000});
    CHECK(!failed && failed.status().code==ErrorCode::policy_verification_failed && writes==1);
    CHECK(!fs::exists(native/"rollback"));
    CgroupCreateOptions retry{.parent=parent,.name="retry",.cpu_quota_us=100000};
    int expected_writes=1;
    for (int error : {EBUSY,EIO}) {
        ++expected_writes;
        fail_write=true; fail_remove=true; remove_error=error;
        auto pending=create_cgroup(retry);
        CHECK(!pending && pending.specified() && pending.status().code==ErrorCode::cleanup_pending);
        CHECK(writes==expected_writes && removals==expected_writes-1 && fs::exists(native/"retry"));
        CHECK(parent.remove().code==ErrorCode::busy);
        CHECK(create_worker({.placement=Placement::child,.cgroup=pending}, [] {}).status().code==ErrorCode::cleanup_pending);
        pending={}; // ownership and parent reservation survive the lost copy
        auto recovered=create_cgroup(retry); CHECK(recovered.status().code==ErrorCode::cleanup_pending);
        CHECK(recovered.remove()); CHECK(!fs::exists(native/"retry"));
    }
    auto migration=create_cgroup({.parent=parent,.name="migration",.cpu_quota_us=100000}); CHECK(migration);
    // Provision separately from startup, avoiding facade state and the
    // single-threaded body-fork guard. The executable uses the same real
    // BodyCgroup::attach migration path and stays gated until verified.
    execution::Runtime runtime;
    auto worker=runtime.create_worker({runtime.root(),{.placement=Placement::child,
        .executable="/bin/true",.isolation=IsolationRequirement::required,.cgroup=migration},{}});
    CHECK(worker);
    auto invalid=runtime.create_context(runtime.root(),{.placement=Placement::child,
        .executable="/bin/true",.isolation=IsolationRequirement::provider_managed,.cgroup=migration});
    CHECK(!invalid && invalid.status().code==ErrorCode::unsupported_feature);
    auto invalid_group=runtime.create_context(runtime.root(),{.placement=Placement::process_group,
        .executable="/bin/true",.isolation=IsolationRequirement::required,.cgroup=migration});
    CHECK(!invalid_group && invalid_group.status().code==ErrorCode::unsupported_feature);
    { execution::RuntimeOptions opts; opts.process_factory=execution::ComponentSelection<execution::ExecutionFactory>::disabled();
      execution::Runtime custom(std::move(opts));
      auto w=custom.create_worker({custom.root(),{.placement=Placement::child,.executable="/bin/true",
          .isolation=IsolationRequirement::required,.cgroup=migration},{}});
      CHECK(w); CHECK(custom.start(*w).code==ErrorCode::unsupported_feature); CHECK(custom.close()); }
    fail_member=true;
    const auto failed_member=runtime.start(*worker);
    const bool consumed=!std::exchange(fail_member,false);
    std::cerr << "migration: consumed=" << consumed << " code=" << static_cast<int>(failed_member.code)
              << " phase=" << static_cast<int>(failed_member.phase) << '\n';
    CHECK(runtime.remove(*worker)); CHECK(runtime.close()); CHECK(migration.remove());
    CHECK(!failed_member && consumed && failed_member.code==ErrorCode::policy_verification_failed);
    CHECK(parent.remove()); CHECK(!fs::exists(native));
    std::cout << "Native configuration rollback and recoverable failed cleanup verified.\n";
}
