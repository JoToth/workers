// Standalone static-library fixture. Never link the Workers shared library here.
#include <Workers/process/process_worker.hpp>
#include "../../src/process/body_cgroup.hpp"
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <signal.h>
#include <thread>
#include <unistd.h>
#include <sys/wait.h>
#include <cerrno>
#include <fcntl.h>
#include <pthread.h>
#include <cstdarg>
#include <new>
#include "../../src/runtime/cpuset.hpp"
#include "../../src/runtime/isolation_launch_protocol.hpp"
using namespace Workers::process;
using namespace std::chrono_literals;
// The production friend is defined only in the execution shared library.
// This isolated executable uses the existing friendship to exercise the exact
// private process entry points without linking that library or mocking a cgroup.
namespace Workers::execution::detail {
class ProcessLease {
public:
    static auto body(ProcessWorker& w, const std::function<void()>& f, Workers::process::detail::BodyCgroup* g=nullptr) { return w.start_body(f,g); }
    static auto executable(ProcessWorker& w, Workers::process::detail::BodyCgroup& g) { return w.start_executable(g); }
};
}
using Access=Workers::execution::detail::ProcessLease;
namespace { pid_t parent; bool dump_before_exec=false; bool wait_for_failed_child=false; bool fail_relocation=false; bool fail_mask=false; }
namespace { thread_local int alloc_countdown=-1; }
void* operator new(std::size_t n) {
    if (alloc_countdown>=0 && alloc_countdown--==0) throw std::bad_alloc();
    if(auto* p=std::malloc(n?n:1)) return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p,std::size_t) noexcept { std::free(p); }
extern "C" void __gcov_dump();
extern "C" [[noreturn]] void __real__exit(int);
extern "C" int __real_execve(const char*,char* const[],char* const[]);
extern "C" [[noreturn]] void __wrap__exit(int code) {
    if (::getpid()!=parent) __gcov_dump();
    __real__exit(code);
}
extern "C" int __wrap_execve(const char* path,char* const args[],char* const env[]) {
    // Only the known success case dumps here. Failure cases dump at _exit.
    if (::getpid()!=parent && dump_before_exec) __gcov_dump();
    return __real_execve(path,args,env);
}
extern "C" ssize_t __real_read(int,void*,size_t);
extern "C" ssize_t __wrap_read(int fd,void* data,size_t size) {
    const auto n=__real_read(fd,data,size);
    // The production parent may kill a rejected child immediately after the
    // errno report. In this single-child fixture wait for its real exit first,
    // without reaping or changing the report returned to production.
    if (::getpid()==parent && wait_for_failed_child && size==sizeof(int) && n==sizeof(int)) {
        siginfo_t info{}; int rc;
        do { rc=::waitid(P_ALL,0,&info,WEXITED|WNOWAIT); } while (rc<0 && errno==EINTR);
        if (rc!=0 || info.si_status!=127) std::abort();
    }
    return n;
}
extern "C" int __real_fcntl(int,int,...);
extern "C" int __wrap_fcntl(int fd,int cmd,...) {
    if (cmd==F_GETFD || cmd==F_GETFL) return __real_fcntl(fd,cmd);
    va_list ap; va_start(ap,cmd);
    if (cmd==F_SETLK || cmd==F_SETLKW || cmd==F_GETLK) {
        auto* arg=va_arg(ap,struct flock*); va_end(ap); return __real_fcntl(fd,cmd,arg);
    }
    if (cmd!=F_DUPFD_CLOEXEC && cmd!=F_SETFD && cmd!=F_SETFL && cmd!=F_DUPFD) std::abort();
    int arg=va_arg(ap,int); va_end(ap);
    if (fail_relocation && cmd==F_DUPFD_CLOEXEC && fd<3) { fail_relocation=false; errno=EMFILE; return -1; }
    return __real_fcntl(fd,cmd,arg);
}
extern "C" int __real_pthread_sigmask(int,const sigset_t*,sigset_t*);
extern "C" int __wrap_pthread_sigmask(int how,const sigset_t* set,sigset_t* old) {
    if (fail_mask) { fail_mask=false; return EINVAL; }
    return __real_pthread_sigmask(how,set,old);
}
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr,"line %d: %s\n",__LINE__,#x); std::abort(); } } while(false)
static void observe(ProcessWorker& w,int code) {
    const auto until=std::chrono::steady_clock::now()+3s;
    while (std::chrono::steady_clock::now()<until) {
        if (auto result=w.exit()) { CHECK(result->kind==ExitKind::exited && result->exit_code==code); CHECK(w.shutdown()); return; }
        std::this_thread::sleep_for(1ms);
    }
    CHECK(false);
}
static void handler(int) {}
int main() {
    parent=::getpid();
    using namespace Workers::runtime::detail;
    CHECK(format_cpu_list({})=="");
    CHECK(format_cpu_list({0,2,4})=="0,2,4");
    CHECK(intersect_cpu_lists({3,1},{1,2,3})==CpuList({1,3}));
    CHECK(intersect_cpu_lists({},{}).empty());
    { CpuList many(128,123); bool caught=false; alloc_countdown=0;
      try { (void)format_cpu_list(many); } catch(const std::bad_alloc&) { caught=true; }
      CHECK(caught && alloc_countdown==-1); }
    { CpuList a{1,2}, b{1,2}; bool caught=false; alloc_countdown=0;
      try { (void)intersect_cpu_lists(std::move(a),b); } catch(const std::bad_alloc&) { caught=true; }
      CHECK(caught && alloc_countdown==-1); }
    { Workers::runtime::isolation_launch_detail::Config c;
      c.policy.require(Workers::runtime::IsolationRequirement::close_inherited_fds);
      c.arguments={"/bin/true"}; auto encoded=Workers::runtime::isolation_launch_detail::encode(c);
      Workers::runtime::isolation_launch_detail::Config decoded;
      CHECK(encoded.ok && Workers::runtime::isolation_launch_detail::decode(encoded.bytes,decoded));
      CHECK(decoded.arguments==c.arguments);
      c.arguments={std::string(Workers::runtime::isolation_launch_detail::max_config,'x')};
      CHECK(!Workers::runtime::isolation_launch_detail::encode(c).ok);
      bool caught=false; alloc_countdown=0;
      try { (void)Workers::runtime::isolation_launch_detail::encode(c); } catch(const std::bad_alloc&) { caught=true; }
      CHECK(caught && alloc_countdown==-1); }

    // An unpinned group must reject verification rather than attest a thread.
    { detail::BodyCgroup group;
      CHECK(group.verify_threads({::gettid()}).code==ErrorCode::policy_verification_failed); }
    { ProcessWorker w({}); CHECK(Access::body(w, []{})); observe(w,0); }
    { ProcessWorker w({}); CHECK(Access::body(w, []{throw 1;})); observe(w,1); }
    { ProcessWorker w({}); detail::BodyCgroup gate; CHECK(gate.prepare_affinity(1)); CHECK(Access::body(w, []{}, &gate)); CHECK(gate.release()); observe(w,0); }
    { ProcessWorker w({}); detail::BodyCgroup gate; CHECK(gate.prepare_affinity(1)); CHECK(Access::body(w, []{std::abort();}, &gate)); gate.cancel(); observe(w,1); }
    { ProcessWorker w({}); CHECK(!Access::body(w, {})); }
    struct sigaction action{}, old{}; action.sa_handler=handler; ::sigemptyset(&action.sa_mask); CHECK(::sigaction(SIGUSR1,&action,&old)==0);
    { ProcessSpec spec; spec.executable="/bin/true"; ProcessWorker w(spec); detail::BodyCgroup gate; CHECK(gate.prepare_affinity(1)); dump_before_exec=true; CHECK(Access::executable(w,gate)); observe(w,0); dump_before_exec=false; }
    { ProcessSpec spec; spec.executable="/dev/null/not-an-executable"; ProcessWorker w(spec); detail::BodyCgroup gate; CHECK(gate.prepare_affinity(1)); wait_for_failed_child=true; CHECK(!Access::executable(w,gate)); wait_for_failed_child=false; CHECK(w.shutdown()); }
    CHECK(::sigaction(SIGUSR1,&old,nullptr)==0);
    { ProcessSpec spec; spec.executable="/bin/true"; ProcessWorker w(spec); detail::BodyCgroup gate;
      CHECK(gate.prepare_affinity(1)); struct sigaction ignore{}, saved{}; ignore.sa_handler=SIG_IGN;
      CHECK(::sigemptyset(&ignore.sa_mask)==0); CHECK(::sigaction(SIGCHLD,&ignore,&saved)==0);
      auto status=Access::executable(w,gate); CHECK(::sigaction(SIGCHLD,&saved,nullptr)==0);
      CHECK(status.code==ErrorCode::invalid_configuration); }
    { ProcessSpec spec; spec.executable="/bin/true"; ProcessWorker w(spec); detail::BodyCgroup gate;
      CHECK(gate.prepare_affinity(1)); fail_mask=true; auto status=Access::executable(w,gate);
      CHECK(!fail_mask && status.code==ErrorCode::spawn_failed); }
    for (bool reject : {true,false}) {
      ProcessSpec spec; spec.executable="/bin/true"; ProcessWorker w(spec); detail::BodyCgroup gate;
      CHECK(gate.prepare_affinity(1)); int in=::dup(0), out=::dup(1); CHECK(in>=3 && out>=3);
      CHECK(::close(0)==0 && ::close(1)==0); fail_relocation=reject; dump_before_exec=!reject;
      auto status=Access::executable(w,gate);
      CHECK(::dup2(in,0)==0 && ::dup2(out,1)==1); ::close(in); ::close(out); dump_before_exec=false;
      CHECK(!fail_relocation); if(reject) CHECK(status.code==ErrorCode::spawn_failed); else { CHECK(status); observe(w,0); }
    }
    std::puts("PASS: real body and gated exec child coverage contract");
}
