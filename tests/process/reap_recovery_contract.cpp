#include "../../tests/support/legacy_request_reply_peer.hpp"
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <spawn.h>
#include <stdexcept>
#include <string_view>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

using namespace Workers::process;
using namespace std::chrono_literals;
namespace {
using Clock = std::chrono::steady_clock;
thread_local bool fixture_active=false;
thread_local unsigned errors_remaining=0;
thread_local pid_t fixture_pid=-1;
thread_local unsigned injections=0, observed_reaps=0;
void require(bool ok,const char* msg) { if (!ok) throw std::runtime_error(msg); }
}
extern "C" pid_t __real_waitpid(pid_t,int*,int);
extern "C" int __real_posix_spawn(pid_t*,const char*,const posix_spawn_file_actions_t*,const posix_spawnattr_t*,char* const[],char* const[]);
extern "C" int __wrap_posix_spawn(pid_t* pid,const char* path,const posix_spawn_file_actions_t* actions,const posix_spawnattr_t* attr,char* const argv[],char* const envp[]) {
    const auto rc=__real_posix_spawn(pid,path,actions,attr,argv,envp);
    if (rc==0 && fixture_active) fixture_pid=*pid;
    return rc;
}
extern "C" pid_t __wrap_waitpid(pid_t pid,int* status,int options) {
    if (fixture_active && pid>0 && pid==fixture_pid && errors_remaining!=0) {
        // Inject only at a real terminal status, without consuming it. Works
        // for either the bounded poll or the historical blocking wait.
        siginfo_t info{}; int rc;
        do { rc=::waitid(P_PID,static_cast<id_t>(pid),&info,WEXITED|WNOWAIT|(options==0?0:WNOHANG)); } while (rc<0 && errno==EINTR);
        if (rc==0 && info.si_pid==pid) {
            --errors_remaining; ++injections;
            errno=EIO; return -1;
        }
        if (rc==0 && options==WNOHANG) return 0;
    }
    const auto rc=__real_waitpid(pid,status,options);
    if (fixture_active && pid==fixture_pid && rc==pid) ++observed_reaps;
    return rc;
}
namespace {
struct Fixture {
    Fixture(){ fixture_active=true; fixture_pid=-1; injections=0; observed_reaps=0; errors_remaining=0; }
    ~Fixture(){
        // Failure-path safety for baseline replay: only wait for our own
        // fixture child; no signals or process-wide reaping.
        fixture_active=false; errors_remaining=0;
        if (fixture_pid>0 && observed_reaps==0) { int status; pid_t rc; do { rc=__real_waitpid(fixture_pid,&status,0); } while (rc<0 && errno==EINTR); }
    }
    void verify_reaped(unsigned expected_injections=1){
        require(injections==expected_injections && fixture_pid>0,"fault boundary not exercised");
        require(observed_reaps==1,"runtime lost ownership after reap error");
        int status=0; errno=0;
        require(__real_waitpid(fixture_pid,&status,WNOHANG)==-1 && errno==ECHILD,"fixture child not reaped");
    }
};
int child(){
    LegacyRequestReplyPeer channel({8,1});
    if (!channel.start(ChildMode::basic,Clock::now()+2s)) return 2;
    const auto event=channel.receive(Clock::now()+2s);
    if (!event.status || event.kind!=ChildEventKind::shutdown) return 3;
    // Ignore graceful shutdown briefly, but self-exit even on a broken test.
    std::this_thread::sleep_for(2s); return 0;
}
ProcessSpec spec(){
    ProcessSpec s; s.legacy_request_reply = true; s.executable=std::filesystem::canonical("/proc/self/exe"); s.arguments={"child"};
    s.max_frame_size=8; s.startup_timeout=2s; s.shutdown_timeout=30ms; return s;
}
void retry(){
    Fixture f; ProcessWorker worker(spec()); require(bool(worker.start()),"start failed");
    errors_remaining=1;
    require(worker.shutdown().code==ErrorCode::termination_failed,"reap error not reported");
    require(injections==1 && observed_reaps==0,"failure did not retain actual wait status");
    require(bool(worker.shutdown()),"retry did not complete cleanup");
    f.verify_reaped();
    const auto exit=worker.exit();
    require(exit && exit->signal==SIGKILL && !exit->exit_code,"actual terminal status lost");
    require(worker.start().code==ErrorCode::invalid_configuration,"failed session restarted");
}
void normal_hard_stop(){
    Fixture f; ProcessWorker worker(spec()); require(bool(worker.start()),"start failed");
    require(worker.shutdown().code==ErrorCode::shutdown_timeout,"missing graceful timeout");
    f.verify_reaped(0);
    const auto exit=worker.exit();
    require(exit && exit->kind==ExitKind::terminated_by_parent && exit->signal==SIGKILL,
            "normal hard-stop result changed");
    require(bool(worker.shutdown()),"repeated shutdown failed after successful reap");
}
void destructor_multiple_retries(){
    Fixture f;
    { ProcessWorker worker(spec()); require(bool(worker.start()),"start failed"); errors_remaining=4; }
    f.verify_reaped(4);
}
void destructor_retry(){
    Fixture f;
    { ProcessWorker worker(spec()); require(bool(worker.start()),"start failed"); errors_remaining=1; }
    f.verify_reaped();
}
}
int main(int argc,char** argv){
    if (argc==2 && std::string_view(argv[1])=="child") return child();
    try {
        if (argc!=1) return 2;
        retry(); std::cout<<"PASS: explicit reap error retains ownership for retry\n";
        destructor_retry(); std::cout<<"PASS: destructor retries recoverable reap error\n";
        destructor_multiple_retries(); std::cout<<"PASS: destructor retains ownership across repeated reap errors\n";
        normal_hard_stop(); std::cout<<"PASS: ordinary hard stop preserves actual terminal status\n";
        return 0;
    } catch (const std::exception& e){ std::cerr<<"FAIL: "<<e.what()<<'\n'; return 5; }
}
