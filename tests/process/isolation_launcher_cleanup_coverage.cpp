// Standalone white-box fixture: compile the real launcher implementation,
// never link this translation unit into the installed launcher or Workers.
#define main workers_isolation_launcher_entry_for_test
#include "../../src/runtime/isolation_launcher.cpp"
#undef main
#include <linux/memfd.h>
#include <utility>
namespace { bool fail_allocation = false; bool fail_pointer_allocation = false; bool fail_ready = false; }
void* operator new(std::size_t n) {
    if (std::exchange(fail_allocation,false) || (fail_pointer_allocation && n == sizeof(char*) && std::exchange(fail_pointer_allocation,false))) throw std::bad_alloc();
    if (auto* p=std::malloc(n?n:1)) return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p,std::size_t) noexcept { std::free(p); }

// Throw only from the ready-report dependency, never from the failure reporter.
extern "C" ssize_t send(int fd,const void* data,size_t n,int flags) {
    if (fail_ready && n==sizeof(Workers::runtime::isolation_launch_detail::SetupError)) {
        Workers::runtime::isolation_launch_detail::SetupError report{};
        std::memcpy(&report,data,n);
        if (report.code==0) { fail_ready=false; throw std::bad_alloc(); }
    }
    return ::syscall(SYS_sendto,fd,data,n,flags,nullptr,0);
}
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr,"line %d: %s\n",__LINE__,#x); return 1; } } while(false)
int main() {
    using namespace Workers::runtime;
    // Fault stage 13 returns before mount; restore CWD even on failure.
    const int cwd_fd = ::open(".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    CHECK(cwd_fd >= 0);
    const int root_error = setup_private_root(13);
    CHECK(::fchdir(cwd_fd) == 0);
    CHECK(::close(cwd_fd) == 0);
    CHECK(root_error == EIO);
    int fd = ::open("/dev/null", O_RDONLY | O_CLOEXEC);
    CHECK(fd >= 0);
    {
        PreparedFds prepared;
        prepared.entries.push_back({-1, 10, fd});
        prepared.entries.push_back({-1, 11, -1});
        // Real RAII cleanup, including the already-invalid snapshot case.
    }
    CHECK(::fcntl(fd, F_GETFD) == -1 && errno == EBADF);
    {
        PreparedFds prepared;
        prepared.entries.push_back({-1, 10, ::open("/dev/null", O_RDONLY | O_CLOEXEC)});
        CHECK(prepared.entries.front().snapshot >= 0);
        prepared.release();
        CHECK(prepared.entries.front().snapshot == -1);
    }
    // The coverage-only CWD restoration can be tested without pivoting the
    // real root. No profile is emitted here; normal process exit records it.
    const int original = ::open(".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    CHECK(original >= 0);
    child_gcov_rootfd = original;
    child_gcov_private_root = true;
    flush_child_coverage(false);
    char cwd[4096];
    CHECK(::getcwd(cwd, sizeof(cwd)) && std::strcmp(cwd,"/") == 0);
    CHECK(::fchdir(original) == 0);
    child_gcov_rootfd = -1;
    child_gcov_private_root = false;
    CHECK(::close(original) == 0);
    // A real sealed configuration FD and gate reach the first allocation
    // in run_launcher. The only mocked dependency is operator new.
    for (int mode : {0,1,2}) {
    int status[2], gate[2];
    CHECK(::socketpair(AF_UNIX, SOCK_SEQPACKET|SOCK_CLOEXEC, 0, status)==0);
    CHECK(::socketpair(AF_UNIX, SOCK_SEQPACKET|SOCK_CLOEXEC, 0, gate)==0);
    int config=static_cast<int>(::syscall(SYS_memfd_create,"launcher-fault",MFD_CLOEXEC|MFD_ALLOW_SEALING));
    CHECK(config>=0);
    isolation_launch_detail::Config cfg;
    cfg.policy.require(IsolationRequirement::close_inherited_fds);
    cfg.arguments={"/bin/true"};
    const auto encoded=isolation_launch_detail::encode(cfg);
    CHECK(encoded.ok && ::write(config,encoded.bytes.data(),encoded.bytes.size())==static_cast<ssize_t>(encoded.bytes.size()));
    CHECK(::lseek(config,0,SEEK_SET)==0);
    CHECK(::fcntl(config,F_ADD_SEALS,F_SEAL_WRITE|F_SEAL_GROW|F_SEAL_SHRINK|F_SEAL_SEAL)==0);
    CHECK(::send(gate[0],"G",1,MSG_NOSIGNAL)==1);
    const auto pid=::fork(); CHECK(pid>=0);
    if (pid==0) {
        const int a=::fcntl(status[1],F_DUPFD_CLOEXEC,20), b=::fcntl(gate[1],F_DUPFD_CLOEXEC,20), c=::fcntl(config,F_DUPFD_CLOEXEC,20);
        if(a<0 || b<0 || c<0 || ::dup2(a,3)!=3 || ::dup2(b,4)!=4 || ::dup2(c,5)!=5) ::_exit(90);
        ::close(a); ::close(b); ::close(c);
        fail_allocation=mode==0; fail_pointer_allocation=mode==1; fail_ready=mode==2;
        workers_isolation_launcher_entry_for_test();
        ::_exit(91);
    }
    ::close(status[1]); ::close(gate[0]); ::close(gate[1]); ::close(config);
    pollfd event{status[0],POLLIN,0};
    CHECK(::poll(&event,1,3000)==1);
    isolation_launch_detail::SetupError report{};
    CHECK(::recv(status[0],&report,sizeof(report),0)==sizeof(report) && report.code==EIO);
    ::close(status[0]); int exit_status{};
    CHECK(::waitpid(pid,&exit_status,0)==pid && WIFEXITED(exit_status) && WEXITSTATUS(exit_status)==127);
    }
    std::puts("PASS: launcher snapshot RAII and coverage CWD restoration");
    return 0;
}
