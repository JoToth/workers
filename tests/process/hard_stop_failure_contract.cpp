#include "../../tests/support/legacy_request_reply_peer.hpp"
#include <cerrno>
#include <chrono>
#include <csignal>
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
thread_local pid_t owned_child = -1;
thread_local bool fixture_active = false, refuse_signal = false;
thread_local unsigned denied = 0, blocking_after_denial = 0;
void require(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
}
extern "C" pid_t __real_waitpid(pid_t,int*,int);
extern "C" int __real_kill(pid_t,int);
extern "C" int __real_posix_spawn(pid_t*,const char*,const posix_spawn_file_actions_t*,const posix_spawnattr_t*,char* const[],char* const[]);
extern "C" int __wrap_posix_spawn(pid_t* pid,const char* path,const posix_spawn_file_actions_t* actions,const posix_spawnattr_t* attr,char* const argv[],char* const envp[]) {
    const auto rc=__real_posix_spawn(pid,path,actions,attr,argv,envp);
    if (rc==0 && fixture_active) owned_child=*pid;
    return rc;
}
extern "C" int __wrap_kill(pid_t pid,int signal) {
    if (fixture_active && refuse_signal && pid>0 && pid==owned_child && signal==SIGKILL) {
        ++denied; errno=EPERM; return -1;
    }
    return __real_kill(pid,signal);
}
extern "C" pid_t __wrap_waitpid(pid_t pid,int* status,int options) {
    if (fixture_active && refuse_signal && denied && pid>0 && pid==owned_child && options==0) {
        // Detect the unsafe blocking wait without hanging the baseline test.
        ++blocking_after_denial; errno=EIO; return -1;
    }
    return __real_waitpid(pid,status,options);
}
namespace {
struct Fixture {
    Fixture(){ fixture_active=true; owned_child=-1; refuse_signal=false; denied=blocking_after_denial=0; }
    ~Fixture(){
        fixture_active=false; refuse_signal=false;
        // Our test child self-exits even if the contract fails.
        if (owned_child>0) { int status; pid_t rc; do { rc=__real_waitpid(owned_child,&status,0); } while (rc<0 && errno==EINTR); }
    }
};
int child(){
    LegacyRequestReplyPeer channel({8,1});
    if (!channel.start(ChildMode::basic,Clock::now()+2s)) return 2;
    // Deliberately finite lifetime regardless of IPC closure.
    std::this_thread::sleep_for(2s); return 17;
}
ProcessSpec spec(){
    ProcessSpec s; s.legacy_request_reply = true; s.executable=std::filesystem::canonical("/proc/self/exe"); s.arguments={"child"};
    s.max_frame_size=8; s.startup_timeout=2s; s.shutdown_timeout=30ms; return s;
}
void denial_and_retry(){
    Fixture f; ProcessWorker worker(spec()); require(bool(worker.start()),"start failed");
    refuse_signal=true;
    const auto first=worker.shutdown();
    const auto second=worker.shutdown();
    refuse_signal=false;
    require(first.code==ErrorCode::termination_failed && second.code==ErrorCode::termination_failed,"denied hard stop not reported");
    require(denied==2 && blocking_after_denial==0,"blocking reap attempted after denied hard stop");
    require(worker.state()==State::failed && !worker.exit(),"unobserved exit reported");
    require(worker.shutdown().code==ErrorCode::shutdown_timeout,"cleanup retry did not preserve hard-stop status");
    const auto exit=worker.exit();
    require(exit && exit->signal==SIGKILL && !exit->exit_code,"actual cleanup status lost");
    int status=0; errno=0;
    require(__real_waitpid(owned_child,&status,WNOHANG)==-1 && errno==ECHILD,"owned child not reaped");
}
}
int main(int argc,char** argv){
    if (argc==2 && std::string_view(argv[1])=="child") return child();
    try {
        if (argc!=1) return 2;
        denial_and_retry(); std::cout<<"PASS: denied hard stop avoids blocking reap and retains ownership for retry\n";
        return 0;
    } catch (const std::exception& e){ std::cerr<<"FAIL: "<<e.what()<<'\n'; return 5; }
}
