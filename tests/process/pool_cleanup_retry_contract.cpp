#include "../../tests/support/legacy_request_reply_peer.hpp"
#include <Workers/process/process_pool.hpp>
#include <cerrno>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <spawn.h>
#include <stdexcept>
#include <string_view>
#include <sys/wait.h>
#include <thread>
#include <vector>
using namespace Workers::process;
using namespace std::chrono_literals;
namespace {
using Clock = std::chrono::steady_clock;
thread_local bool fixture_active=false, fault=false;
thread_local pid_t victim=-1;
thread_local unsigned startup_errors=0, startup_injections=0;
enum class ReplacementFault { none, delayed_ready, spawn_error };
thread_local ReplacementFault replacement_fault=ReplacementFault::none;
thread_local std::vector<pid_t> children;
void require(bool ok,const char* message){if(!ok) throw std::runtime_error(message);}
}
extern "C" pid_t __real_waitpid(pid_t,int*,int);
extern "C" int __real_posix_spawn(pid_t*,const char*,const posix_spawn_file_actions_t*,const posix_spawnattr_t*,char* const[],char* const[]);
extern "C" pid_t __wrap_waitpid(pid_t pid,int* status,int options){
    if(fixture_active && startup_errors && pid>0 && pid==victim){--startup_errors;++startup_injections;errno=EIO;return -1;}
    if(fixture_active && fault && pid>0 && pid==victim){errno=EIO;return -1;}
    return __real_waitpid(pid,status,options);
}
extern "C" int __wrap_posix_spawn(pid_t* pid,const char* path,const posix_spawn_file_actions_t* actions,const posix_spawnattr_t* attr,char* const argv[],char* const envp[]){
    if(fixture_active && replacement_fault==ReplacementFault::spawn_error){
        replacement_fault=ReplacementFault::none;
        return ENOENT;
    }
    char delayed_mode[]="delayed-replacement";
    char* delayed_argv[]={argv[0],delayed_mode,nullptr};
    const bool delay=fixture_active && replacement_fault==ReplacementFault::delayed_ready;
    const int rc=__real_posix_spawn(pid,path,actions,attr,delay?delayed_argv:argv,envp);
    if(delay){
        replacement_fault=ReplacementFault::none;
        if(rc==0){victim=*pid;startup_errors=4;}
    }
    if(rc==0 && fixture_active){children.push_back(*pid);if(victim<0)victim=*pid;}
    return rc;
}
namespace {
struct Fixture {
    Fixture(){children.clear();children.reserve(8);victim=-1;fault=false;startup_errors=startup_injections=0;replacement_fault=ReplacementFault::none;fixture_active=true;}
    ~Fixture(){fixture_active=false;fault=false;startup_errors=0;for(auto pid:children){int status;pid_t rc;do{rc=__real_waitpid(pid,&status,0);}while(rc<0&&errno==EINTR);}}
};
int child(bool slow){
    LegacyRequestReplyPeer channel({8,1});
    if(!channel.start(ChildMode::basic,Clock::now()+2s))return 2;
    if(slow){std::this_thread::sleep_for(5s);return 17;}
    const auto event=channel.receive(Clock::now()+2s);
    return event.status ? 0 : 3;
}
ProcessSpec spec(bool slow){ProcessSpec s; s.legacy_request_reply = true;s.executable=std::filesystem::canonical("/proc/self/exe");s.arguments={slow?"slow-child":"child"};s.max_frame_size=8;s.startup_timeout=2s;s.shutdown_timeout=30ms;return s;}
void reaped(pid_t pid){siginfo_t info{};errno=0;require(::waitid(P_PID,static_cast<id_t>(pid),&info,WEXITED|WNOHANG|WNOWAIT)==-1 && errno==ECHILD,"owned child not reaped");}
void retry_shutdown(){
    Fixture f; ProcessPool pool({spec(true),spec(false)});
    require(bool(pool.start()),"start failed"); const auto handle=pool.slot_handle(0);require(handle.has_value(),"no handle");
    fault=true;const auto first=pool.shutdown();
    require(first.code==ErrorCode::termination_failed,"cleanup failure not reported");
    require(!pool.slot_handle(0)&&!pool.is_current(*handle)&&!pool.unexpected_exit(*handle),"inactive handle still visible");
    require(!pool.supervise_once(),"supervision allowed during pending cleanup");
    require(children.size()==2,"unexpected spawn");reaped(children[1]);
    require(pool.start().code==ErrorCode::invalid_configuration,"restart allowed before cleanup");
    require(children.size()==2,"restart spawned child before cleanup");
    require(pool.shutdown().code==ErrorCode::termination_failed,"repeated shutdown falsely succeeded");
    fault=false;const auto retry=pool.shutdown();
    require(retry.code==ErrorCode::shutdown_timeout || bool(retry),"cleanup retry failed");reaped(victim);
    require(bool(pool.shutdown()),"cleanup not idempotent");
    require(bool(pool.start()),"new lifetime refused after cleanup");
    require(!pool.is_current(*handle),"old handle revived");
    const auto final=pool.shutdown();require(final.code==ErrorCode::shutdown_timeout||bool(final),"final cleanup failed");
    reaped(children[2]);reaped(children[3]);
}
void retry_start_rollback(){
    Fixture f;auto missing=spec(false);missing.executable=missing.executable/"not-a-directory";
    ProcessPool pool({spec(true),missing});fault=true;
    require(pool.start().code==ErrorCode::spawn_failed,"startup error changed");
    require(!pool.slot_handle(0),"partial pool published handle");
    require(children.size()==1,"unexpected initial spawn count");
    require(pool.start().code==ErrorCode::invalid_configuration,"rollback ownership was discarded");
    require(children.size()==1,"spawn allowed during rollback cleanup");
    fault=false;const auto retry=pool.shutdown();require(retry.code==ErrorCode::shutdown_timeout||bool(retry),"rollback cleanup retry failed");reaped(victim);
    require(bool(pool.shutdown()),"rollback cleanup not idempotent");
}
void retry_failed_candidate(){
    Fixture f;auto delayed=spec(true);delayed.arguments={"delayed-child"};delayed.startup_timeout=30ms;
    ProcessPool pool({delayed});startup_errors=4;
    require(pool.start().code==ErrorCode::startup_timeout,"candidate startup error changed");
    require(startup_injections==4 && children.size()==1,"candidate recovery seam not exercised");
    reaped(victim);
    require(!pool.slot_handle(0),"failed candidate published handle");
    require(bool(pool.shutdown()),"failed candidate left cleanup outstanding");
    require(pool.start().code==ErrorCode::startup_timeout,"fresh startup refused after cleanup");
    require(children.size()==2,"fresh startup did not spawn");reaped(children[1]);
}
void await_exit(ProcessPool& pool,ProcessPool::SlotHandle handle){
    const auto deadline=Clock::now()+2s;
    while(!pool.unexpected_exit(handle) && Clock::now()<deadline)std::this_thread::sleep_for(2ms);
    require(pool.unexpected_exit(handle).has_value(),"initial child did not exit");
}
void retry_failed_replacement(){
    Fixture f;auto exiting=spec(false);exiting.arguments={"exit-child"};exiting.startup_timeout=200ms;
    ProcessPool pool({exiting,spec(false)});
    require(bool(pool.start()),"initial pool start failed");
    const auto old=pool.slot_handle(0),healthy=pool.slot_handle(1);
    require(old&&healthy,"missing initial handles");await_exit(pool,*old);
    replacement_fault=ReplacementFault::delayed_ready;
    require(pool.supervise_once().code==ErrorCode::startup_timeout,"replacement startup error changed");
    require(children.size()==3 && startup_injections==4,"replacement recovery seam not exercised");
    reaped(children[2]);
    require(pool.is_current(*old)&&pool.is_current(*healthy),"cleaned replacement retired active pool");
    require(bool(pool.supervise_once()),"failed replacement consumed restart opportunity");
    require(children.size()==4&&!pool.is_current(*old)&&pool.is_current(*healthy),"replacement handle semantics changed");
    const auto final=pool.shutdown();require(final.code==ErrorCode::shutdown_timeout||bool(final),"final cleanup failed");
    reaped(children[1]);reaped(children[3]);
}
void retry_spawn_error(){
    Fixture f;auto exiting=spec(false);exiting.arguments={"exit-child"};
    ProcessPool pool({exiting,spec(false)},RestartBudget{1,1min});
    require(bool(pool.start()),"initial pool start failed");
    const auto old=pool.slot_handle(0),healthy=pool.slot_handle(1);
    require(old&&healthy,"missing initial handles");await_exit(pool,*old);
    replacement_fault=ReplacementFault::spawn_error;
    require(pool.supervise_once().code==ErrorCode::spawn_failed,"replacement spawn failure changed");
    require(pool.is_current(*old)&&pool.is_current(*healthy),"childless failure retired active pool");
    require(children.size()==2,"failed spawn created child");
    require(bool(pool.supervise_once()),"failed spawn consumed restart budget");
    require(children.size()==3&&!pool.is_current(*old)&&pool.is_current(*healthy),"replacement handle semantics changed");
    const auto final=pool.shutdown();require(final.code==ErrorCode::shutdown_timeout||bool(final),"final cleanup failed");
    reaped(children[1]);reaped(children[2]);
}
}
int main(int argc,char** argv){
    if(argc==2){const std::string_view mode=argv[1];if(mode=="delayed-replacement"){std::this_thread::sleep_for(2s);return 17;}if(mode=="exit-child"){LegacyRequestReplyPeer channel({8,1});if(!channel.start(ChildMode::basic,Clock::now()+2s))return 2;std::this_thread::sleep_for(50ms);return 0;}if(mode=="delayed-child"){std::this_thread::sleep_for(5s);return 17;}if(mode=="child"||mode=="slow-child")return child(mode=="slow-child");return 2;}
    try{retry_shutdown();std::cout<<"PASS: pool shutdown retains unresolved ownership and invalidates handles\n";retry_start_rollback();std::cout<<"PASS: failed pool startup retains rollback ownership for retry\n";retry_failed_candidate();std::cout<<"PASS: failed startup candidate reaped before return\n";retry_failed_replacement();std::cout<<"PASS: failed supervision candidate reaped and active pool preserved\n";retry_spawn_error();std::cout<<"PASS: childless replacement failure preserves active pool and restart budget\n";return 0;}
    catch(const std::exception& e){std::cerr<<"FAIL: "<<e.what()<<'\n';return 5;}
}
