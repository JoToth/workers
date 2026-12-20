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
thread_local pid_t owned=-1;
thread_local bool active=false, hard_sent=false, defer_status=false;
thread_local unsigned polls=0, blocking=0, errors=0, injected=0;
thread_local bool lose_status=false;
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
    const int rc=__real_kill(pid,signal);
    if(active && pid>0 && pid==owned && signal==SIGKILL && rc==0) hard_sent=true;
    return rc;
}
extern "C" pid_t __wrap_waitpid(pid_t pid,int* status,int options){
    if(active && pid>0 && pid==owned && errors){--errors;++injected;errno=EIO;return -1;}
    if(active && hard_sent && pid>0 && pid==owned && lose_status){
        int actual=0;pid_t rc;do{rc=__real_waitpid(pid,&actual,0);}while(rc<0&&errno==EINTR);
        lose_status=false;if(rc!=pid)return rc;errno=ECHILD;return -1;
    }
    if(active && hard_sent && pid>0 && pid==owned && defer_status){
        if(options==0) ++blocking;
        else { ++polls; return 0; }
    }
    return __real_waitpid(pid,status,options);
}
namespace {
struct Fixture {
    Fixture(){active=true;owned=-1;hard_sent=false;defer_status=false;polls=blocking=errors=injected=0;lose_status=false;}
    ~Fixture(){active=false;defer_status=false;errors=0;lose_status=false;if(owned>0){int s=0;pid_t rc;do{rc=__real_waitpid(owned,&s,0);}while(rc<0&&errno==EINTR);}}
    void verify_reaped(){siginfo_t info{};errno=0;require(::waitid(P_PID,static_cast<id_t>(owned),&info,WEXITED|WNOHANG|WNOWAIT)==-1 && errno==ECHILD,"own child not reaped");}
};
int child(bool ready){
    if(ready){LegacyRequestReplyPeer ch({8,1});if(!ch.start(ChildMode::basic,Clock::now()+2s))return 2;std::this_thread::sleep_for(3s);}
    else std::this_thread::sleep_for(3s);
    return 17;
}
ProcessSpec spec(bool ready=true){
    ProcessSpec s; s.legacy_request_reply = true;s.executable=std::filesystem::canonical("/proc/self/exe");s.arguments={"child",ready?"ready":"silent"};s.max_frame_size=8;s.startup_timeout=ready?2s:30ms;s.shutdown_timeout=30ms;s.request_timeout=40ms;return s;
}
void retry(ProcessWorker& w,Fixture& f){
    defer_status=false;require(bool(w.shutdown()),"cleanup retry failed");auto e=w.exit();require(e && e->signal==SIGKILL,"actual exit missing");f.verify_reaped();
}
void check_budget(Clock::time_point start){
    require(hard_sent && blocking==0 && polls>1,"automatic path used blocking reap");
    const auto elapsed=Clock::now()-start;require(elapsed>=950ms && elapsed<2500ms,"automatic budget not respected");
}
void legacy(){
    Fixture f;ProcessWorker w(spec());require(bool(w.start()),"start failed");defer_status=true;auto t=Clock::now();auto r=w.shutdown();check_budget(t);
    require(r.code==ErrorCode::reap_timeout,"legacy reap timeout not reported");require(w.state()==State::failed && !w.exit(),"unobserved exit reported");retry(w,f);
}
void emergency(){
    Fixture f;ProcessWorker w(spec());require(bool(w.start()),"start failed");defer_status=true;auto t=Clock::now();auto r=w.request({});check_budget(t);
    require(r.status.code==ErrorCode::request_timeout,"request result changed");require(w.state()==State::failed && !w.exit(),"unobserved exit reported");retry(w,f);
}
void startup(){
    Fixture f;ProcessWorker w(spec(false));defer_status=true;auto t=Clock::now();auto r=w.start();
    require(r.code==ErrorCode::startup_timeout,"startup result changed");
    f.verify_reaped(); // Before any state(), exit(), shutdown() or destruction.
    require(hard_sent && polls>1 && blocking==1 && Clock::now()-t>=950ms,"startup did not finish synchronous cleanup");
    require(w.state()==State::failed && w.exit() && w.exit()->signal==SIGKILL,"actual startup exit missing");
    require(bool(w.shutdown()),"startup left cleanup outstanding");
}
void startup_repeated_error(){
    Fixture f;ProcessWorker w(spec(false));errors=4;const auto r=w.start();
    require(r.code==ErrorCode::startup_timeout && injected==4,"startup failure category or retry count changed");
    f.verify_reaped();require(w.state()==State::failed && w.exit().has_value(),"startup exit missing");
}
void startup_ownership_loss(){
    Fixture f;ProcessWorker w(spec(false));lose_status=true;const auto r=w.start();
    require(r.code==ErrorCode::termination_failed,"startup concealed ownership loss");
    f.verify_reaped();require(w.state()==State::failed && !w.exit(),"ownership loss invented exit");
    require(w.shutdown().code==ErrorCode::termination_failed,"ownership loss not sticky");
}
void destructor_fallback(){
    Fixture f;auto t=Clock::now();{ProcessWorker w(spec());require(bool(w.start()),"start failed");defer_status=true;t=Clock::now();}
    require(hard_sent && polls>1 && blocking==1,"bounded destructor attempt and synchronous fallback not exercised");
    require(Clock::now()-t>=950ms,"destructor skipped bounded attempt");f.verify_reaped();
}
}
int main(int argc,char** argv){
    if(argc==3 && std::string_view(argv[1])=="child")return child(std::string_view(argv[2])=="ready");
    try{if(argc!=1)return 2;
        legacy();std::cout<<"PASS: legacy shutdown has finite default reap budget\n";
        emergency();std::cout<<"PASS: request timeout bounds automatic reap and retains ownership\n";
        startup();std::cout<<"PASS: startup timeout completes synchronous reap before return\n";
        startup_repeated_error();std::cout<<"PASS: startup retries repeated observation errors\n";
        startup_ownership_loss();std::cout<<"PASS: startup reports ownership loss without inventing exit\n";
        destructor_fallback();std::cout<<"PASS: destructor bounded attempt retains synchronous final collection\n";
        return 0;
    }catch(const std::exception& e){std::cerr<<"FAIL: "<<e.what()<<'\n';return 5;}
}
