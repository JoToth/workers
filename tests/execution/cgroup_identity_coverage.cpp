#include <Workers/Workers.hpp>
#include "../../src/execution/cgroup_access.hpp"
#include "../../src/process/body_cgroup.hpp"
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <sys/stat.h>
#include <unistd.h>
#include <string_view>
#include <sys/syscall.h>
namespace {
const char* target=nullptr;
bool changed=false;
bool foreign_pid=false;
}
extern "C" pid_t getpid() noexcept {
    const auto pid=static_cast<pid_t>(::syscall(SYS_getpid));
    return foreign_pid ? pid+1 : pid;
}
extern "C" int statx(int fd,const char* path,int flags,unsigned mask,struct statx* info) noexcept {
    using Fn=int(*)(int,const char*,int,unsigned,struct statx*);
    static auto real=reinterpret_cast<Fn>(dlsym(RTLD_NEXT,"statx"));
    if (!real) std::abort();
    const int result=real(fd,path,flags,mask,info);
    if (result==0 && target && path && !*path) {
        char link[64], name[4096];
        std::snprintf(link,sizeof(link),"/proc/self/fd/%d",fd);
        const auto n=::readlink(link,name,sizeof(name));
        if(n>0) {
            const std::string_view actual(name,n), root(target);
            if(actual==root || (actual.starts_with(root) && actual.size()>root.size() && actual[root.size()]=='/')) {
                ++info->stx_mnt_id; changed=true;
            }
        }
    }
    return result;
}
#define CHECK(x) do { if(!(x)) { std::fprintf(stderr,"%d: %s\n",__LINE__,#x); return 1; } } while(false)
int main() {
    using namespace Workers;
    // Registry is empty: no owned native group can be orphaned by the PID probe.
    auto invalid=open_cgroup({.path="/tmp",.cpu_quota_us=100000}); CHECK(!invalid);
    foreign_pid=true;
    auto foreign=open_cgroup({.path="/tmp",.cpu_quota_us=100000});
    foreign_pid=false; CHECK(!foreign);
    auto restored=open_cgroup({.path="/tmp",.cpu_quota_us=100000}); CHECK(!restored);
    const char* path=std::getenv("WORKERS_TEST_THREADED_CGROUP");
    const char* quota=std::getenv("WORKERS_TEST_THREADED_CPU_QUOTA_US");
    if(!path || !quota) return 77;
    auto group=open_cgroup({.path=path,.cpu_quota_us=std::stoull(quota),.mode=CgroupMode::threaded}); CHECK(group);
    process::detail::BodyCgroup probe;
    target=path;
    process::detail::BodyCgroup baseline;
    CHECK(baseline.pin({.path=path,.cpu_quota_us=std::stoull(quota),.mode=CgroupMode::threaded},1));
    auto denied=execution::detail::CgroupAccess::prepare_threads(group,probe,1);
    target=nullptr;
    CHECK(probe.identity().stx_mnt_id==baseline.identity().stx_mnt_id);
    CHECK(changed && denied.code==ErrorCode::policy_verification_failed && denied.phase==execution::Phase::startup);
    CHECK(group.remove());
    return 0;
}
