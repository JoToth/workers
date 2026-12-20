#include <Workers/process/process_worker.hpp>
#include "protocol.hpp"
#include <chrono>
#include <atomic>
#include <cerrno>
#include <filesystem>
#include <future>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

using namespace Workers::process;
using namespace std::chrono_literals;
namespace {
using Clock = std::chrono::steady_clock;
thread_local bool retain_peer = false;
int held_peer = -1;
std::atomic<pid_t> observed_reap{-1};
void require(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
struct PeerRetention {
    PeerRetention() { retain_peer = true; }
    ~PeerRetention() { retain_peer = false; if (held_peer >= 0) ::close(held_peer); held_peer = -1; }
};
int child(std::string_view mode) {
    if (!detail::write_frame(3,{detail::Type::ready,0,{}},Clock::now()+3s)) return 1;
    if (mode == "idle-exit") return 25;
    detail::Frame frame{};
    if (!detail::read_frame(3,frame,8,Clock::now()+3s) || frame.type!=detail::Type::request) return 2;
    if (mode == "exit") return 23;
    // Send a response in two pieces, with an idle interval inside the frame.
    std::byte header[16]{};
    header[0]=std::byte{1}; header[2]=std::byte{3}; header[4]=std::byte{1};
    for (unsigned i=0;i<8;++i) header[8+i]=std::byte((frame.id>>(8*i))&0xff);
    if (::send(3,header,sizeof header,MSG_NOSIGNAL)!=sizeof header) return 3;
    if (mode == "partial-exit") return 24;
    std::this_thread::sleep_for(250ms);
    const std::byte value{42};
    if (::send(3,&value,1,MSG_NOSIGNAL)!=1) return 4;
    if (!detail::read_frame(3,frame,8,Clock::now()+3s) || frame.type!=detail::Type::shutdown) return 5;
    return 0;
}
ProcessSpec spec_for(std::string_view mode) {
    ProcessSpec spec; spec.legacy_request_reply = true;
    spec.executable=std::filesystem::canonical("/proc/self/exe");
    spec.arguments={"child",std::string(mode)};
    spec.startup_timeout=3s; spec.request_timeout=3s; spec.shutdown_timeout=500ms; spec.max_frame_size=8;
    return spec;
}
void exits_without_eof(std::string_view mode, int code) {
    PeerRetention fixture;
    ProcessWorker worker(spec_for(mode));
    require(bool(worker.start()) && held_peer>=0,"test peer not retained");
    // No state()/exit()/shutdown() calls until the waiting request completes.
    auto response=std::async(std::launch::async,[&]{ return worker.request({}); });
    const bool ready=response.wait_for(1500ms)==std::future_status::ready;
    if (!ready) (void)worker.shutdown();
    const auto result=response.get();
    require(ready,"child exit was not observed independently of EOF");
    require(result.status.code==ErrorCode::worker_exited,"unexpected request terminal status");
    const auto exit=worker.exit();
    require(worker.state()==State::exited && exit && exit->exit_code==code && !exit->signal,"actual exit not preserved");
    require(bool(worker.shutdown()),"cleanup failed");
}
void idle_exit() {
    PeerRetention fixture;
    observed_reap.store(-1);
    ProcessWorker worker(spec_for("idle-exit"));
    require(bool(worker.start()) && held_peer>=0,"test peer not retained");
    const auto deadline=Clock::now()+1500ms;
    // Observe the runtime's actual successful waitpid, without any API query.
    while (observed_reap.load()<0 && Clock::now()<deadline) std::this_thread::sleep_for(5ms);
    require(observed_reap.load()>0,"idle child was not independently reaped");
    const auto exit=worker.exit();
    require(worker.state()==State::exited && exit && exit->exit_code==25 && !exit->signal,"idle exit not preserved");
    require(bool(worker.shutdown()),"idle cleanup failed");
}
void slow_frame() {
    ProcessWorker worker(spec_for("slow"));
    require(bool(worker.start()),"start failed");
    const auto response=worker.request({});
    require(bool(response.status) && response.payload==ByteBuffer{std::byte{42}},"idle interval corrupted a frame");
    require(bool(worker.shutdown()),"graceful cleanup failed");
}
}
extern "C" int __real_socketpair(int,int,int,int[2]);
extern "C" int __wrap_socketpair(int domain,int type,int protocol,int fds[2]) {
    const int result=__real_socketpair(domain,type,protocol,fds);
    if (result==0 && retain_peer) {
        retain_peer=false;
        held_peer=::fcntl(fds[1],F_DUPFD_CLOEXEC,4);
        if (held_peer<0) { ::close(fds[0]); ::close(fds[1]); return -1; }
    }
    return result;
}
extern "C" pid_t __real_waitpid(pid_t,int*,int);
extern "C" pid_t __wrap_waitpid(pid_t pid,int* status,int options) {
    const auto result=__real_waitpid(pid,status,options);
    if (result>0 && result==pid) observed_reap.store(result);
    return result;
}
int main(int argc,char** argv) {
    if (argc==3 && std::string_view(argv[1])=="child") return child(argv[2]);
    if (argc!=1) return 2;
    try {
        exits_without_eof("exit",23); std::cout<<"PASS: pending request sees exit without IPC EOF\n";
        exits_without_eof("partial-exit",24); std::cout<<"PASS: partial frame sees exit without IPC EOF\n";
        idle_exit(); std::cout<<"PASS: idle child reaped without an API query\n";
        slow_frame(); std::cout<<"PASS: live slow frame remains intact\n";
        return 0;
    } catch (const std::exception& e) { std::cerr<<"FAIL: "<<e.what()<<'\n'; return 5; }
}
