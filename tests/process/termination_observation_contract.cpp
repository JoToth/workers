#include <Workers/process/configured_process_worker.hpp>
#include "protocol.hpp"
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <sys/wait.h>
#include <unistd.h>

using namespace Workers::process;
using namespace std::chrono_literals;
namespace {
enum class Boundary { none, normal_exit, other_signal, term_failure };
thread_local Boundary boundary = Boundary::none;
thread_local unsigned interceptions = 0;
thread_local pid_t observed_child = -1;
void require(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
void on_term(int) { ::_exit(23); }
int child() {
    struct sigaction action{};
    action.sa_handler = on_term;
    if (::sigemptyset(&action.sa_mask) != 0 || ::sigaction(SIGTERM, &action, nullptr) != 0) return 1;
    action.sa_handler = SIG_DFL;
    if (::sigaction(SIGUSR1, &action, nullptr) != 0) return 2;
    sigset_t unblock;
    if (::sigemptyset(&unblock) != 0 || ::sigaddset(&unblock,SIGTERM) != 0 ||
        ::sigaddset(&unblock,SIGUSR1) != 0 || ::sigprocmask(SIG_UNBLOCK,&unblock,nullptr) != 0) return 3;
    if (!detail::write_frame(3,{detail::Type::ready,0,{}},std::chrono::steady_clock::now()+3s)) return 4;
    detail::Frame frame{};
    if (!detail::read_frame(3,frame,8,std::chrono::steady_clock::now()+5s) || frame.type!=detail::Type::shutdown) return 5;
    for (;;) ::pause();
}
ProcessSpec spec_for() {
    ProcessSpec spec; spec.legacy_request_reply = true;
    spec.executable=std::filesystem::canonical("/proc/self/exe");
    spec.arguments={"child"};
    spec.startup_timeout=3s;
    spec.shutdown_timeout=60ms;
    spec.max_frame_size=8;
    return spec;
}
struct ScopedBoundary {
    explicit ScopedBoundary(Boundary mode) { boundary=mode; interceptions=0; observed_child=-1; }
    ~ScopedBoundary() { boundary=Boundary::none; }
};
void verify_reaped() {
    require(interceptions==1 && observed_child>0,"fixture boundary not executed exactly once");
    int status=0;
    errno=0;
    require(::waitpid(observed_child,&status,WNOHANG)==-1 && errno==ECHILD,"owned child not reaped");
}
void race(Boundary mode) {
    ProcessWorker worker(spec_for());
    require(bool(worker.start()),"start failed");
    {
        ScopedBoundary fixture(mode);
        require(worker.shutdown().code==ErrorCode::shutdown_timeout,"missing graceful timeout");
        verify_reaped();
    }
    const auto exit=worker.exit();
    require(exit.has_value(),"missing actual exit");
    if (mode==Boundary::normal_exit) {
        require(worker.state()==State::exited && exit->kind==ExitKind::exited && exit->exit_code==23 && !exit->signal,
                "normal exit overwritten by attempted hard stop");
    } else {
        require(worker.state()==State::crashed && exit->kind==ExitKind::signaled && exit->signal==SIGUSR1 && !exit->exit_code,
                "observed signal overwritten by attempted hard stop");
    }
    require(bool(worker.shutdown()),"repeated shutdown failed");
    require(worker.exit()->kind==exit->kind && worker.exit()->exit_code==exit->exit_code && worker.exit()->signal==exit->signal,
            "terminal exit changed");
    require(worker.start().code==ErrorCode::invalid_configuration,"terminal instance restarted");
}
void term_failure() {
    ProcessWorker worker(spec_for());
    require(bool(worker.start()),"start failed");
    {
        ScopedBoundary fixture(Boundary::term_failure);
        require(worker.shutdown_with_escalation(1h).code==ErrorCode::shutdown_timeout,"missing graceful timeout");
        verify_reaped();
    }
    const auto exit=worker.exit();
    require(worker.state()==State::killed && exit && exit->kind==ExitKind::terminated_by_parent && exit->signal==SIGKILL && !exit->exit_code,
            "TERM refusal did not retain hard cleanup");
}
} // namespace
extern "C" int __real_kill(pid_t,int);
extern "C" int __wrap_kill(pid_t pid,int signal) {
    // Test-only seam: the current thread is shutting down its own child.
    // WNOWAIT observes exit without taking reaping ownership from Workers.
    if (boundary==Boundary::term_failure && signal==SIGTERM) {
        boundary=Boundary::none; ++interceptions; observed_child=pid;
        errno=ESRCH; return -1;
    }
    if ((boundary==Boundary::normal_exit || boundary==Boundary::other_signal) && signal==SIGKILL) {
        const auto mode=boundary;
        boundary=Boundary::none; ++interceptions; observed_child=pid;
        if (pid<=0 || __real_kill(pid,mode==Boundary::normal_exit?SIGTERM:SIGUSR1)!=0) std::abort();
        siginfo_t info{};
        int rc;
        do { rc=::waitid(P_PID,static_cast<id_t>(pid),&info,WEXITED|WNOWAIT); } while (rc==-1 && errno==EINTR);
        if (rc!=0 || info.si_pid!=pid) std::abort();
    }
    return __real_kill(pid,signal);
}
int main(int argc,char** argv) {
    if (argc==2 && std::string_view(argv[1])=="child") return child();
    try {
        if (argc==2 && std::string_view(argv[1])=="normal-only") { race(Boundary::normal_exit); return 0; }
        if (argc!=1) return 2;
        race(Boundary::normal_exit); std::cout<<"PASS: actual normal exit at hard-stop boundary\n";
        race(Boundary::other_signal); std::cout<<"PASS: actual other signal at hard-stop boundary\n";
        term_failure(); std::cout<<"PASS: TERM send failure and mandatory reap\n";
        return 0;
    } catch (const std::exception& e) { std::cerr<<"FAIL: "<<e.what()<<'\n'; return 5; }
}
