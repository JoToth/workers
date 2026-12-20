#include <Workers/process/process_worker.hpp>
#include "protocol.hpp"
#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <future>
#include <iostream>
#include <mutex>
#include <spawn.h>
#include <stdexcept>
#include <string_view>
#include <sys/socket.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <unistd.h>

using namespace Workers::process;
using namespace std::chrono_literals;
namespace {
using Clock = std::chrono::steady_clock;
enum class Boundary { external, term_grace, hard_stop_reap };
std::atomic<bool> active{false}, externally_reaped{false}, allow_receiver{false};
std::atomic<pid_t> child_pid{-1};
std::atomic<unsigned> stale_signal_attempts{0};
thread_local bool fixture_owner=false;
thread_local unsigned delayed_observations=0, interrupted_observations=0;
Boundary boundary=Boundary::external;
int held_peer=-1;
std::mutex fixture_signal_gate;
void require(bool ok,const char* message) { if (!ok) throw std::runtime_error(message); }
}
extern "C" pid_t __real_waitpid(pid_t,int*,int);
extern "C" int __real_kill(pid_t,int);
extern "C" int __real_socketpair(int,int,int,int[2]);
extern "C" int __real_posix_spawn(pid_t*,const char*,const posix_spawn_file_actions_t*,const posix_spawnattr_t*,char* const[],char* const[]);
namespace {
struct Fixture {
    explicit Fixture(Boundary mode=Boundary::external) {
        boundary=mode; child_pid=-1; externally_reaped=false; allow_receiver=false;
        stale_signal_attempts=0; delayed_observations=0; interrupted_observations=0; fixture_owner=true; active=true;
    }
    ~Fixture() {
        active=false; fixture_owner=false;
        if (held_peer>=0) ::close(held_peer);
        held_peer=-1;
    }
    void external_reap() {
        // Serialize the actual test-side reap with every forwarded test signal.
        std::lock_guard gate(fixture_signal_gate);
        const auto pid=child_pid.load();
        require(pid>0,"fixture has no child");
        int status=0; pid_t rc;
        do { rc=__real_waitpid(pid,&status,0); } while (rc<0 && errno==EINTR);
        require(rc==pid,"fixture did not reap its own child");
        externally_reaped=true;
    }
};
int child(std::string_view mode) {
    struct sigaction action{};
    action.sa_handler=SIG_DFL;
    sigset_t unblock;
    if (::sigemptyset(&action.sa_mask)!=0 || ::sigaction(SIGTERM,&action,nullptr)!=0 ||
        ::sigemptyset(&unblock)!=0 || ::sigaddset(&unblock,SIGTERM)!=0 ||
        ::sigprocmask(SIG_UNBLOCK,&unblock,nullptr)!=0) return 5;
    if (!detail::write_frame(3,{detail::Type::ready,0,{}},Clock::now()+2s)) return 1;
    if (mode=="exit") return 23;
    detail::Frame frame{};
    if (!detail::read_frame(3,frame,8,Clock::now()+3s)) return 2;
    if (mode=="request-exit") return frame.type==detail::Type::request ? 24 : 3;
    if (frame.type!=detail::Type::shutdown) return 4;
    // The test process is the only owner of this fixture child.
    for (;;) ::pause();
}
ProcessSpec spec_for(std::string_view mode) {
    ProcessSpec spec; spec.legacy_request_reply = true; spec.executable=std::filesystem::canonical("/proc/self/exe");
    spec.arguments={"child",std::string(mode)}; spec.max_frame_size=8;
    spec.startup_timeout=2s; spec.shutdown_timeout=60ms; spec.request_timeout=900ms;
    return spec;
}
void verify_terminal(ProcessWorker& worker) {
    require(worker.state()==State::failed,"ownership loss not terminal failed state");
    require(!worker.exit(),"invented child exit status after loss");
    require(worker.shutdown().code==ErrorCode::termination_failed,"ownership failure not sticky");
    require(worker.start().code==ErrorCode::invalid_configuration,"failed session restarted");
    require(stale_signal_attempts.load()==0,"signal attempted after observed ownership loss");
}
void before_shutdown() {
    Fixture fixture;
    { ProcessWorker worker(spec_for("exit"));
      require(bool(worker.start()) && held_peer>=0,"start failed");
      fixture.external_reap(); interrupted_observations=1;
      require(worker.shutdown().code==ErrorCode::termination_failed,"shutdown concealed ownership loss");
      require(interrupted_observations==0,"interrupted observation not exercised");
      require(stale_signal_attempts.load()==0,"shutdown attempted stale signal after interrupted observation");
      verify_terminal(worker); }
    require(stale_signal_attempts.load()==0,"destruction attempted stale signal");
}
void destructor_only() {
    Fixture fixture;
    { ProcessWorker worker(spec_for("exit"));
      require(bool(worker.start()) && held_peer>=0,"start failed");
      fixture.external_reap(); }
    require(stale_signal_attempts.load()==0,"destruction attempted stale signal without a prior query");
}
void pending_request() {
    Fixture fixture;
    { ProcessWorker worker(spec_for("request-exit"));
      require(bool(worker.start()) && held_peer>=0,"start failed");
      auto response=std::async(std::launch::async,[&]{ return worker.request({}); });
      fixture.external_reap(); allow_receiver=true;
      require(response.wait_for(2s)==std::future_status::ready,"pending request did not complete");
      require(response.get().status.code==ErrorCode::termination_failed,"pending request concealed ownership loss");
      verify_terminal(worker); }
    require(stale_signal_attempts.load()==0,"destruction attempted stale signal");
}
void during_grace() {
    Fixture fixture;
    { ProcessWorker worker(spec_for("exit"));
      require(bool(worker.start()),"start failed");
      fixture.external_reap(); delayed_observations=1;
      require(worker.shutdown().code==ErrorCode::termination_failed,"graceful observation concealed ownership loss");
      verify_terminal(worker); }
    require(stale_signal_attempts.load()==0,"destruction attempted stale signal");
}
void during_term_grace() {
    Fixture fixture(Boundary::term_grace);
    { ProcessWorker worker(spec_for("ignore")); require(bool(worker.start()),"start failed");
      require(worker.shutdown_with_escalation(100ms).code==ErrorCode::termination_failed,"TERM observation concealed ownership loss");
      require(externally_reaped.load(),"TERM fixture did not reap child");
      verify_terminal(worker); }
    require(stale_signal_attempts.load()==0,"destruction attempted stale signal");
}
void hard_stop_reap_loss() {
    Fixture fixture(Boundary::hard_stop_reap);
    { ProcessWorker worker(spec_for("ignore")); require(bool(worker.start()),"start failed");
      require(worker.shutdown().code==ErrorCode::termination_failed,"hard-stop reap concealed ownership loss");
      require(externally_reaped.load(),"hard-stop reap fixture did not run");
      verify_terminal(worker); }
    require(stale_signal_attempts.load()==0,"destruction attempted stale signal");
}
}
extern "C" int __wrap_posix_spawn(pid_t* pid,const char* path,const posix_spawn_file_actions_t* actions,const posix_spawnattr_t* attr,char* const argv[],char* const envp[]) {
    const int rc=__real_posix_spawn(pid,path,actions,attr,argv,envp);
    if (rc==0 && active && fixture_owner) child_pid=*pid;
    return rc;
}
extern "C" int __wrap_socketpair(int domain,int type,int protocol,int fds[2]) {
    const int rc=__real_socketpair(domain,type,protocol,fds);
    if (rc==0 && active && fixture_owner) {
        held_peer=::fcntl(fds[1],F_DUPFD_CLOEXEC,4);
        if (held_peer<0) { ::close(fds[0]); ::close(fds[1]); return -1; }
    }
    return rc;
}
extern "C" pid_t __wrap_waitpid(pid_t pid,int* status,int options) {
    if (active && pid>0 && pid==child_pid.load()) {
        if (externally_reaped) {
            if (options==WNOHANG && !fixture_owner && !allow_receiver) return 0;
            if (options==WNOHANG && fixture_owner && interrupted_observations>0) { --interrupted_observations; errno=EINTR; return -1; }
            if (options==WNOHANG && fixture_owner && delayed_observations>0) { --delayed_observations; return 0; }
            errno=ECHILD; return -1;
        }
        // Exclusive fixture gate while the real test-side reap is in progress.
        if (options==WNOHANG && boundary==Boundary::external) return 0;
        if (fixture_owner && boundary==Boundary::hard_stop_reap) {
            const auto rc=__real_waitpid(pid,status,options);
            if (rc==pid) { externally_reaped=true; errno=ECHILD; return -1; }
            return rc;
        }
    }
    return __real_waitpid(pid,status,options);
}
extern "C" int __wrap_kill(pid_t pid,int signal) {
    if (active && pid==child_pid.load() && pid>0) {
        // Never forward a test signal after its own child has been reaped.
        std::lock_guard gate(fixture_signal_gate);
        if (externally_reaped) { ++stale_signal_attempts; errno=ESRCH; return -1; }
        if (fixture_owner && boundary==Boundary::term_grace && signal==SIGTERM) {
            const int rc=__real_kill(pid,signal);
            if (rc!=0) std::abort();
            int status=0; pid_t result;
            do { result=__real_waitpid(pid,&status,0); } while (result<0 && errno==EINTR);
            if (result!=pid) std::abort();
            externally_reaped=true; return 0;
        }
    }
    return __real_kill(pid,signal);
}
int main(int argc,char** argv) {
    if (argc==3 && std::string_view(argv[1])=="child") return child(argv[2]);
    try {
        if (argc==2 && std::string_view(argv[1])=="red") { before_shutdown(); return 0; }
        if (argc!=1) return 2;
        before_shutdown(); std::cout<<"PASS: lost ownership before shutdown\n";
        destructor_only(); std::cout<<"PASS: destructor refuses stale child identity\n";
        pending_request(); std::cout<<"PASS: pending request sees ownership loss\n";
        during_grace(); std::cout<<"PASS: lost ownership during graceful wait\n";
        during_term_grace(); std::cout<<"PASS: lost ownership during TERM grace\n";
        hard_stop_reap_loss(); std::cout<<"PASS: hard-stop reap loss remains terminal\n";
        return 0;
    } catch (const std::exception& e) { std::cerr<<"FAIL: "<<e.what()<<'\n'; return 5; }
}
