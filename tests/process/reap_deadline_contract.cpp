#include "../../tests/support/legacy_request_reply_peer.hpp"
#include <Workers/process/cooperative_process_worker.hpp>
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
using Clock=std::chrono::steady_clock;
enum class Delay { none, no_status, interrupted, finite };
thread_local pid_t owned=-1;
thread_local bool active=false, hard_sent=false;
thread_local Delay delay=Delay::none;
thread_local unsigned polls=0, blocking=0;
void require(bool ok,const char* msg){ if(!ok) throw std::runtime_error(msg); }
}
extern "C" pid_t __real_waitpid(pid_t,int*,int);
extern "C" int __real_kill(pid_t,int);
extern "C" int __real_posix_spawn(pid_t*,const char*,const posix_spawn_file_actions_t*,const posix_spawnattr_t*,char* const[],char* const[]);
extern "C" int __wrap_posix_spawn(pid_t* pid,const char* path,const posix_spawn_file_actions_t* actions,const posix_spawnattr_t* attr,char* const argv[],char* const envp[]){
    const int rc=__real_posix_spawn(pid,path,actions,attr,argv,envp);
    if(rc==0 && active) owned=*pid;
    return rc;
}
extern "C" int __wrap_kill(pid_t pid,int signal){
    const int rc=__real_kill(pid,signal);
    if(active && pid>0 && pid==owned && signal==SIGKILL && rc==0) hard_sent=true;
    return rc;
}
extern "C" pid_t __wrap_waitpid(pid_t pid,int* status,int options){
    if(active && hard_sent && pid>0 && pid==owned && delay!=Delay::none){
        if(options==0){ ++blocking; errno=EIO; return -1; }
        ++polls;
        if(delay==Delay::interrupted){errno=EINTR;return -1;}
        if(delay==Delay::no_status || (delay==Delay::finite && polls<=3)) return 0;
    }
    return __real_waitpid(pid,status,options);
}
namespace {
struct ResetDelay { ~ResetDelay(){delay=Delay::none;} };
struct Fixture {
    Fixture(){active=true;owned=-1;hard_sent=false;delay=Delay::none;polls=blocking=0;}
    ~Fixture(){
        active=false;delay=Delay::none;
        // Own fixture has a finite lifetime even if a test assertion fails.
        if(owned>0){int status=0;pid_t rc;do{rc=__real_waitpid(owned,&status,0);}while(rc<0&&errno==EINTR);}
    }
    void verify_reaped(){int status=0;errno=0;require(__real_waitpid(owned,&status,WNOHANG)==-1 && errno==ECHILD,"child not reaped");}
};
int child(bool graceful,bool cooperative){
    LegacyRequestReplyPeer ch({8,1});
    if(!ch.start(cooperative?ChildMode::cooperative_cancellation:ChildMode::basic,Clock::now()+2s))return 2;
    if(graceful){auto e=ch.receive(Clock::now()+2s);return e.status && e.kind==ChildEventKind::shutdown?0:3;}
    std::this_thread::sleep_for(2s);return 17;
}
ProcessSpec spec(bool graceful=false,bool cooperative=false){
    ProcessSpec s; s.legacy_request_reply = true;s.executable=std::filesystem::canonical("/proc/self/exe");s.arguments={"child",graceful?"graceful":"delay",cooperative?"cooperative":"basic"};s.max_frame_size=8;s.startup_timeout=2s;s.shutdown_timeout=graceful?500ms:30ms;return s;
}
Status bounded(ProcessWorker& w,std::chrono::milliseconds budget){
#ifdef WORKERS_R03L_BASELINE_REPLAY
    (void)budget; return w.shutdown_with_escalation(0ms);
#else
    return w.shutdown_with_deadlines(0ms,budget);
#endif
}
void timeout_case(Delay mode){
    Fixture f;ProcessWorker w(spec());require(bool(w.start()),"start failed");ResetDelay reset;delay=mode;
    auto t=Clock::now();auto result=bounded(w,25ms);auto elapsed=Clock::now()-t;
#ifdef WORKERS_R03L_BASELINE_REPLAY
    require(result.code!=ErrorCode::termination_failed && blocking==0,"baseline used a blocking reap instead of bounded observation");
#else
    require(result.code==ErrorCode::reap_timeout,"reap timeout not distinguished");
#endif
    require(hard_sent && blocking==0 && polls>1,"nonblocking wait contract not exercised");
    require(elapsed>=25ms && elapsed<1s,"reap budget not respected");
    // Avoid reaping from the assertion path while the delayed-status fixture is active.
    if(mode==Delay::no_status) require(w.state()==State::failed && !w.exit(),"unobserved exit reported");
    delay=Delay::none;
    auto retry=w.shutdown();require(retry || retry.code==ErrorCode::shutdown_timeout,"retry did not complete cleanup");
    auto e=w.exit();require(e && e->signal==SIGKILL && !e->exit_code,"actual terminal result lost");
    f.verify_reaped();
}
void finite_delay(){
    Fixture f;ProcessWorker w(spec());require(bool(w.start()),"start failed");ResetDelay reset;delay=Delay::finite;
    require(bounded(w,500ms).code==ErrorCode::shutdown_timeout,"ordinary shutdown timeout changed");
    require(hard_sent && polls>=4 && blocking==0,"delayed terminal observation not exercised");
    auto e=w.exit();require(e && e->signal==SIGKILL && e->kind==ExitKind::terminated_by_parent,"actual terminal result lost");f.verify_reaped();
}
#ifndef WORKERS_R03L_BASELINE_REPLAY
void validation_and_wrappers(){
    {Fixture f;ProcessWorker w(spec(true));require(bool(w.start()),"start failed");
    require(w.shutdown_with_deadlines(0ms,0ms).code==ErrorCode::invalid_configuration,"zero reap budget accepted");
    require(w.shutdown_with_deadlines(0ms,-1ms).code==ErrorCode::invalid_configuration,"negative reap budget accepted");
    require(w.shutdown_with_deadlines(0ms,2h).code==ErrorCode::invalid_configuration,"oversized reap budget accepted");
    require(w.shutdown_with_deadlines(-1ms,20ms).code==ErrorCode::invalid_configuration,"negative TERM grace accepted");
    require(w.state()==State::running && bool(w.shutdown_with_deadlines(0ms,20ms)),"invalid configuration mutated worker");f.verify_reaped();}
    {Fixture f;ConfiguredProcessWorker w(spec(true),IpcLimits{});require(bool(w.start()) && bool(w.shutdown_with_deadlines(0ms,100ms)),"configured wrapper failed");f.verify_reaped();}
    {Fixture f;CooperativeProcessWorker w(spec(true,true),IpcLimits{});require(bool(w.start()) && bool(w.shutdown_with_deadlines(0ms,100ms)),"cooperative wrapper failed");f.verify_reaped();}
}
#endif
}
int main(int argc,char** argv){
    if(argc==4 && std::string_view(argv[1])=="child")return child(std::string_view(argv[2])=="graceful",std::string_view(argv[3])=="cooperative");
    try{
        if(argc!=1)return 2;
        timeout_case(Delay::no_status);std::cout<<"PASS: reap deadline preserves ownership and retry\n";
        timeout_case(Delay::interrupted);std::cout<<"PASS: repeated EINTR does not extend reap deadline\n";
        finite_delay();std::cout<<"PASS: terminal status collected within budget\n";
#ifndef WORKERS_R03L_BASELINE_REPLAY
        validation_and_wrappers();std::cout<<"PASS: invalid budgets and all three public worker APIs\n";
#endif
        return 0;
    }catch(const std::exception& e){std::cerr<<"FAIL: "<<e.what()<<'\n';return 5;}
}
