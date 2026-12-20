#include "../../tests/support/legacy_request_reply_peer.hpp"
#include <atomic>
#include <cerrno>
#include <fcntl.h>
#include <chrono>
#include <filesystem>
#include <future>
#include <new>
#include <iostream>
#include <stdexcept>
#include <system_error>
#include <string_view>
#include <thread>
#include <poll.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

using namespace Workers::process;
using namespace std::chrono_literals;
namespace {
using Clock=std::chrono::steady_clock;
thread_local bool capture_pair=false;
thread_local unsigned fail_thread_number=0, thread_injections=0, startup_wait_errors=0, startup_wait_injections=0;
thread_local bool throw_ready_recv=false, track_startup_wait=false;
thread_local pid_t startup_pid=-1;
std::atomic<int> parent_fd{-1};
std::atomic<bool> track_observer{false};
std::atomic<unsigned> observer_waits{0}, uninterruptible_sleeps{0};
const auto main_thread = std::this_thread::get_id();
std::atomic<bool> stalled{false}, release_reader{false}, marker_sent{false};
void require(bool ok,const char* why){if(!ok)throw std::runtime_error(why);}
struct Fixture {
    Fixture(){stalled=false;release_reader=false;marker_sent=false;capture_pair=true;}
    ~Fixture(){release_reader=true;capture_pair=false;parent_fd=-1;}
};
ProcessSpec spec(bool live){
    ProcessSpec s; s.legacy_request_reply = true;s.executable=std::filesystem::canonical("/proc/self/exe");
    s.arguments={"child",live?"live":"exit"};s.max_frame_size=64;
    s.startup_timeout=3s;s.request_timeout=4s;s.shutdown_timeout=500ms;return s;
}
int child(bool live){
    LegacyRequestReplyPeer ch({64,1});if(!ch.start(ChildMode::basic,Clock::now()+3s))return 1;
    auto event=ch.receive(Clock::now()+3s);if(!event.status || event.kind!=ChildEventKind::request)return 2;
    if(!ch.reply(event.id,ByteBuffer(32,std::byte{42}),Clock::now()+3s))return 3;
    // Test-only synchronization: the child cannot exit until its parent's
    // receiver has entered the controlled payload-read stall.
    pollfd p{3,POLLIN,0};if(::poll(&p,1,3000)!=1)return 4;
    char marker{};if(::recv(3,&marker,1,0)!=1 || marker!='X')return 5;
    if(!live)return 27;
    event=ch.receive(Clock::now()+3s);
    return event.status && event.kind==ChildEventKind::shutdown?0:6;
}
void run(bool live){
    Fixture fixture;ProcessWorker worker(spec(live));require(bool(worker.start()),"start failed");
    auto response=std::async(std::launch::async,[&]{return worker.request({});});
    const auto limit=Clock::now()+2s;
    while(!stalled.load() && Clock::now()<limit)std::this_thread::sleep_for(1ms);
    const bool entered=stalled.load();
    const bool ready=response.wait_for(live?200ms:1000ms)==std::future_status::ready;
    // Always release the reader before cleanup, including RED. No state(),
    // exit(), shutdown(), or test-side reaping can drive observation above.
    release_reader=true;
    const auto result=response.get();
    require(entered && marker_sent.load(),"fixture did not stall payload receive");
    if(live){
        require(!ready,"live request completed while its receiver was stalled");
        require(result.status && result.id==1 && result.payload==ByteBuffer(32,std::byte{42}),"live response corrupted");
    }else{
        require(ready,"stalled receiver prevented independent child-exit observation");
        require(result.status.code==ErrorCode::worker_exited && result.id==1,"pending request did not observe actual exit");
        auto status=worker.exit();require(status && status->exit_code==27 && !status->signal,"actual exit not preserved");
    }
    require(bool(worker.shutdown()),"cleanup failed");
}
int idle_child(){
    LegacyRequestReplyPeer ch({64,1});if(!ch.start(ChildMode::basic,Clock::now()+3s))return 1;
    auto event=ch.receive(Clock::now()+3s);
    return event.status && event.kind==ChildEventKind::shutdown?0:2;
}
void observer_wait_interruptible(){
    auto s=spec(true);s.arguments={"idle-child"};
    ProcessWorker worker(std::move(s));
    observer_waits=0;uninterruptible_sleeps=0;track_observer=true;
    const auto started=worker.start();
    const auto limit=Clock::now()+2s;
    while(observer_waits.load()<2 && Clock::now()<limit)std::this_thread::sleep_for(1ms);
    const auto observations=observer_waits.load();
    const auto stopped=worker.shutdown();
    track_observer=false;
    require(bool(started) && observations>=2,"periodic observer did not run");
    require(bool(stopped) && worker.exit() && worker.exit()->exit_code==0,"idle child cleanup failed");
    require(uninterruptible_sleeps.load()==0,"observer used an unconditional polling sleep");
}
void verify_startup_cleanup(ProcessWorker& worker, const Status& status){
    require(startup_pid>0,"startup child not observed");
    siginfo_t info{};errno=0;
    require(::waitid(P_PID,static_cast<id_t>(startup_pid),&info,WEXITED|WNOHANG|WNOWAIT)==-1 && errno==ECHILD,"startup child not reaped before return");
    require(parent_fd>=0 && ::fcntl(parent_fd,F_GETFD)==-1 && errno==EBADF,"startup IPC not closed");
    require(status.code==ErrorCode::resource_limit,"startup resource failure not reported");
    require(worker.state()==State::failed && worker.exit().has_value(),"startup rollback failed to collect child");
    require(bool(worker.shutdown()),"startup rollback left cleanup outstanding");
}
void thread_start_failure(unsigned number){
    Fixture fixture;ProcessWorker worker(spec(false));
    fail_thread_number=number;thread_injections=0;startup_wait_errors=4;startup_wait_injections=0;
    track_startup_wait=true;startup_pid=-1;
    const auto status=worker.start();
    fail_thread_number=0;startup_wait_errors=0;track_startup_wait=false;
    require(startup_wait_injections==4,"startup cleanup retry not exercised");
    require(thread_injections==1,"thread construction seam not exercised");
    verify_startup_cleanup(worker,status);
}
void ready_read_exception(){
    Fixture fixture;ProcessWorker worker(spec(false));
    throw_ready_recv=true;track_startup_wait=true;startup_pid=-1;
    const auto status=worker.start();
    track_startup_wait=false;
    require(!throw_ready_recv,"READY exception seam not exercised");
    verify_startup_cleanup(worker,status);
}
}
// Same GNU/Linux test-only thread-construction seam as the existing syscall
// fault suite. Only the current test thread is armed, never the observer.
extern "C" void __real__ZNSt6thread15_M_start_threadESt10unique_ptrINS_6_StateESt14default_deleteIS1_EEPFvvE(void*,void*,void*);
extern "C" void __wrap__ZNSt6thread15_M_start_threadESt10unique_ptrINS_6_StateESt14default_deleteIS1_EEPFvvE(void* self,void* state,void* init){
    if(fail_thread_number && --fail_thread_number==0){++thread_injections;throw std::system_error(std::make_error_code(std::errc::resource_unavailable_try_again));}
    __real__ZNSt6thread15_M_start_threadESt10unique_ptrINS_6_StateESt14default_deleteIS1_EEPFvvE(self,state,init);
}
extern "C" int __real_socketpair(int,int,int,int[2]);
extern "C" int __wrap_socketpair(int domain,int type,int protocol,int fds[2]){
    const int rc=__real_socketpair(domain,type,protocol,fds);
    if(rc==0 && capture_pair){capture_pair=false;parent_fd=fds[0];}return rc;
}
extern "C" ssize_t __real_recv(int,void*,size_t,int);
extern "C" ssize_t __wrap_recv(int fd,void* data,size_t count,int flags){
    if(throw_ready_recv && fd==parent_fd.load()){throw_ready_recv=false;throw std::bad_alloc();}
    if(fd==parent_fd.load() && count==32 && !stalled.exchange(true)){
        const char marker='X';marker_sent=(::send(fd,&marker,1,MSG_NOSIGNAL)==1);
        const auto limit=Clock::now()+3s;
        while(!release_reader.load() && Clock::now()<limit)std::this_thread::sleep_for(1ms);
    }
    return __real_recv(fd,data,count,flags);
}
// Inspect only this fixture's parent observer. No injected wait result, no
// wall-clock shutdown threshold, and no change to the actual child status.
extern "C" pid_t __real_waitpid(pid_t,int*,int);
extern "C" pid_t __wrap_waitpid(pid_t pid,int* status,int options){
    if(track_startup_wait && pid>0)startup_pid=pid;
    if(startup_wait_errors && pid>0){--startup_wait_errors;++startup_wait_injections;errno=EIO;return -1;}
    if(track_observer && std::this_thread::get_id()!=main_thread && options==WNOHANG)++observer_waits;
    return __real_waitpid(pid,status,options);
}
extern "C" int __real_nanosleep(const timespec*,timespec*);
extern "C" int __wrap_nanosleep(const timespec* requested,timespec* remaining){
    if(track_observer && std::this_thread::get_id()!=main_thread && requested &&
       requested->tv_sec==0 && requested->tv_nsec==50000000)++uninterruptible_sleeps;
    return __real_nanosleep(requested,remaining);
}
int main(int argc,char** argv){
    if(argc==2 && std::string_view(argv[1])=="idle-child")return idle_child();
    if(argc==3 && std::string_view(argv[1])=="child")return child(std::string_view(argv[2])=="live");
    if(argc!=1)return 2;
    try{
        run(false);std::cout<<"PASS: pending request sees child exit during stalled receiver\n";
        run(true);std::cout<<"PASS: live stalled receiver resumes without corrupting response\n";
        thread_start_failure(1);std::cout<<"PASS: observer thread startup failure rolls back child\n";
        thread_start_failure(2);std::cout<<"PASS: receiver thread startup failure joins observer and rolls back child\n";
        ready_read_exception();std::cout<<"PASS: post-spawn READY exception closes IPC and reaps child\n";
        observer_wait_interruptible();std::cout<<"PASS: periodic observer wait is interruptible\n";
        return 0;
    }catch(const std::exception& e){std::cerr<<"FAIL: "<<e.what()<<'\n';return 5;}
}
