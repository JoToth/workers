#include <Workers/Workers.hpp>
#include <cerrno>
#include <cstdlib>
#include <dlfcn.h>
#include <iostream>
#include <sys/wait.h>
#include <signal.h>
#include <unistd.h>
#include <sched.h>

namespace {
int countdown = -1;
pid_t first = -1;
int faults{};
bool fail_sigchld_query=false;
int sigchld_faults=0;
bool fail_affinity=false;
}
extern "C" int sched_getaffinity(pid_t pid,size_t size,cpu_set_t* mask) noexcept {
    using Fn=int(*)(pid_t,size_t,cpu_set_t*);
    static auto real=reinterpret_cast<Fn>(dlsym(RTLD_NEXT,"sched_getaffinity"));
    if (!real) std::abort();
    if (fail_affinity) { fail_affinity=false; errno=EIO; return -1; }
    return real(pid,size,mask);
}
extern "C" pid_t fork() noexcept {
    using Fork = pid_t(*)();
    static auto real = reinterpret_cast<Fork>(dlsym(RTLD_NEXT, "fork"));
    if (!real) std::abort();
    if (countdown == 0) { countdown = -1; ++faults; errno = EAGAIN; return -1; }
    const bool track = countdown > 0;
    if (track) --countdown;
    const auto pid = real();
    if (track && pid > 0) first = pid;
    return pid;
}
extern "C" int sigaction(int sig, const struct sigaction* action, struct sigaction* old) noexcept {
    using Action=int(*)(int,const struct sigaction*,struct sigaction*);
    static auto real=reinterpret_cast<Action>(dlsym(RTLD_NEXT,"sigaction"));
    if (!real) std::abort();
    if (fail_sigchld_query && sig==SIGCHLD && !action) {
        fail_sigchld_query=false; ++sigchld_faults; errno=EIO; return -1;
    }
    return real(sig,action,old);
}
int main() {
    using namespace Workers;
    {
        execution::Runtime runtime;
        auto reject = [&] {
            auto worker=runtime.create_worker({runtime.root(),{.placement=Placement::child},{}}, [](std::stop_token) {std::abort();}, false);
            if (!worker) std::abort();
            auto status=runtime.start(*worker);
            if (!runtime.remove(*worker)) std::abort();
            return status;
        };
        fail_affinity=true;
        if (reject().code!=ErrorCode::startup_failed || fail_affinity) return 8;
        fail_sigchld_query=true;
        if (reject().code!=ErrorCode::startup_failed || sigchld_faults!=1) return 4;
        struct sigaction ignore{}, previous{};
        ignore.sa_handler=SIG_IGN;
        ::sigemptyset(&ignore.sa_mask);
        if (::sigaction(SIGCHLD,&ignore,&previous)!=0) return 5;
        auto autoreap=reject();
        if (::sigaction(SIGCHLD,&previous,nullptr)!=0) return 6;
        if (autoreap.code!=ErrorCode::invalid_configuration || !runtime.close()) return 7;
    }
    countdown = 1;
    auto group = create_worker({.placement=Placement::process_group,.processes=2}, [] {
        for (;;) ::pause();
    });
    if (group.status().code != ErrorCode::startup_failed || faults != 1 || first <= 0) return 1;
    // Pool startup owns and rolls back the first actual child before returning.
    int status{};
    if (::waitpid(first, &status, WNOHANG) != -1 || errno != ECHILD) return 2;
    if (!Workers::stop()) return 3;
    std::cout << "Injected second fork failure: first child reaped, service cleanup succeeded\n";
}
