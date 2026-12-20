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
using Clock=std::chrono::steady_clock;
enum class Fault { none, interrupted, nonterminal, error, after_first, after_term };
thread_local pid_t owned=-1;
thread_local bool active=false;
thread_local Fault fault=Fault::none;
thread_local unsigned calls=0, signals=0, term_signals=0;
void require(bool ok,const char* msg){if(!ok) throw std::runtime_error(msg);}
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
    if(active && pid>0 && pid==owned){++signals;if(signal==SIGTERM)++term_signals;}
    return __real_kill(pid,signal);
}
extern "C" pid_t __wrap_waitpid(pid_t pid,int* status,int options){
    if(active && owned==pid && pid>0 && options==WNOHANG){
        ++calls;
        if(fault==Fault::interrupted && calls<=64){errno=EINTR;return -1;}
        if(fault==Fault::nonterminal){fault=Fault::none;*status=(SIGSTOP<<8)|0x7f;return pid;}
        if(fault==Fault::error || (fault==Fault::after_first && calls>1) || (fault==Fault::after_term && term_signals>0)){errno=EIO;return -1;}
    }
    return __real_waitpid(pid,status,options);
}
namespace {
struct Fixture {
    Fixture(){active=true;owned=-1;fault=Fault::none;calls=signals=term_signals=0;}
    ~Fixture(){active=false;fault=Fault::none;if(owned>0){int s=0;pid_t rc;do{rc=__real_waitpid(owned,&s,WNOHANG);}while(rc<0&&errno==EINTR);if(rc==0){__real_kill(owned,SIGKILL);do{rc=__real_waitpid(owned,&s,0);}while(rc<0&&errno==EINTR);}}}
    void verify_reaped(){int s=0;errno=0;require(__real_waitpid(owned,&s,WNOHANG)==-1 && errno==ECHILD,"own child not reaped");}
};
// Reset the fault before worker destruction, even if a test assertion throws.
struct ResetFault {~ResetFault(){fault=Fault::none;}};
int child(){
    LegacyRequestReplyPeer ch({8,1});if(!ch.start(ChildMode::basic,Clock::now()+2s))return 2;
    std::this_thread::sleep_for(3s);return 17;
}
ProcessSpec spec(){
    ProcessSpec s; s.legacy_request_reply = true;s.executable=std::filesystem::canonical("/proc/self/exe");s.arguments={"child"};s.max_frame_size=8;s.startup_timeout=2s;s.shutdown_timeout=30ms;s.request_timeout=40ms;return s;
}
void retry(ProcessWorker& w,Fixture& f){
    fault=Fault::none;auto r=w.shutdown();require(bool(r) || r.code==ErrorCode::shutdown_timeout,"cleanup retry failed");require(w.exit().has_value(),"actual exit missing");f.verify_reaped();
}
void interrupted(){
    Fixture f;ProcessWorker w(spec());ResetFault reset;require(bool(w.start()),"start failed");
    calls=0;fault=Fault::interrupted;require(w.state()==State::running,"interrupted observation changed state");
    require(calls<=8,"unbounded observation retry");
    calls=0;auto r=w.shutdown();require(r.code==ErrorCode::termination_failed,"uncertain shutdown not reported");
    require(calls<=8 && signals==0,"signal attempted without successful observation");
    retry(w,f);
}
void nonterminal(){
    Fixture f;ProcessWorker w(spec());ResetFault reset;require(bool(w.start()),"start failed");fault=Fault::nonterminal;
    require(w.state()==State::running && !w.exit(),"nonterminal status fabricated exit");
    auto r=w.shutdown();require(r.code==ErrorCode::shutdown_timeout,"nonterminal status lost ownership");require(w.exit().has_value(),"terminal status missing");f.verify_reaped();
}
void uncertain_initial(){
    Fixture f;ProcessWorker w(spec());ResetFault reset;require(bool(w.start()),"start failed");fault=Fault::error;
    auto r=w.shutdown();require(r.code==ErrorCode::termination_failed,"observation error not reported");require(signals==0,"signal attempted on uncertain status");require(w.state()==State::failed && !w.exit(),"uncertain exit reported");retry(w,f);
}
void uncertain_grace(){
    Fixture f;ProcessWorker w(spec());ResetFault reset;require(bool(w.start()),"start failed");calls=0;fault=Fault::after_first;
    auto r=w.shutdown_with_escalation(20ms);require(r.code==ErrorCode::termination_failed,"grace observation error not reported");require(signals==0,"TERM attempted on uncertain status");retry(w,f);
}
void uncertain_after_term(){
    Fixture f;ProcessWorker w(spec());ResetFault reset;require(bool(w.start()),"start failed");fault=Fault::after_term;
    auto r=w.shutdown_with_escalation(20ms);require(r.code==ErrorCode::termination_failed,"post-TERM observation error not reported");require(term_signals==1 && signals==1,"hard stop attempted on uncertain status");retry(w,f);
}
}
int main(int argc,char** argv){
    if(argc==2 && std::string_view(argv[1])=="child")return child();
    try{if(argc!=1)return 2;
        interrupted();std::cout<<"PASS: interrupted exit observation has bounded retries\n";
        nonterminal();std::cout<<"PASS: nonterminal status preserves ownership\n";
        uncertain_initial();std::cout<<"PASS: uncertain initial observation refuses signal and preserves retry\n";
        uncertain_grace();std::cout<<"PASS: uncertain graceful observation refuses TERM\n";
        uncertain_after_term();std::cout<<"PASS: uncertain post-TERM observation refuses hard stop\n";
        return 0;
    }catch(const std::exception& e){std::cerr<<"FAIL: "<<e.what()<<'\n';return 5;}
}
