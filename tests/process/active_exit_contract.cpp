#include <Workers/process/process_worker.hpp>
#include "protocol.hpp"
#include <atomic>
#include <chrono>
#include <filesystem>
#include <future>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>

using namespace Workers::process;
using namespace std::chrono_literals;
namespace {
using Clock = std::chrono::steady_clock;
thread_local bool capture_pair = false;
int held_peer = -1;
std::atomic<int> slow_fd{-1};
std::atomic<unsigned> progress_reads{0};
void require(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
struct Fixture {
    Fixture() { progress_reads.store(0); capture_pair=true; }
    ~Fixture() {
        capture_pair=false; slow_fd.store(-1);
        if (held_peer>=0) ::close(held_peer);
        held_peer=-1;
    }
};
ProcessSpec spec_for(std::string_view mode) {
    ProcessSpec spec; spec.legacy_request_reply = true;
    spec.executable=std::filesystem::canonical("/proc/self/exe");
    spec.arguments={"child",std::string(mode)};
    spec.max_frame_size=4096;
    spec.startup_timeout=3s; spec.request_timeout=4s; spec.shutdown_timeout=500ms;
    return spec;
}
int child(std::string_view mode) {
    if (!detail::write_frame(3,{detail::Type::ready,0,{}},Clock::now()+3s)) return 1;
    detail::Frame frame{};
    if (!detail::read_frame(3,frame,4096,Clock::now()+4s) || frame.type!=detail::Type::request) return 2;
    const auto size = mode=="active-exit" ? 4096u : 128u;
    if (!detail::write_frame(3,{detail::Type::response,frame.id,ByteBuffer(size,std::byte{42})},Clock::now()+3s)) return 3;
    if (mode=="active-exit") return 26;
    if (!detail::read_frame(3,frame,4096,Clock::now()+4s) || frame.type!=detail::Type::shutdown) return 4;
    return 0;
}
void active_exit() {
    Fixture fixture;
    ProcessWorker worker(spec_for("active-exit"));
    require(bool(worker.start()) && held_peer>=0,"test peer not retained");
    auto response=std::async(std::launch::async,[&]{return worker.request({});});
    // Buffered, valid payload remains readable throughout the test's slow read
    // sequence. No state/exit query or external reap may drive observation.
    const bool ready=response.wait_for(1500ms)==std::future_status::ready;
    if (!ready) (void)worker.shutdown();
    const auto result=response.get();
    require(ready,"active IPC starved direct-child exit observation");
    require(progress_reads.load()>0,"no actual payload progress observed");
    require(result.status.code==ErrorCode::worker_exited && result.id==1,"pending request did not report actual child exit");
    const auto exit=worker.exit();
    require(worker.state()==State::exited && exit && exit->exit_code==26 && !exit->signal,"actual exit not preserved");
    require(bool(worker.shutdown()),"cleanup failed");
}
void active_live() {
    Fixture fixture;
    ProcessWorker worker(spec_for("active-live"));
    require(bool(worker.start()) && held_peer>=0,"test peer not retained");
    const auto result=worker.request({});
    require(result.status && result.id==1 && result.payload==ByteBuffer(128,std::byte{42}),"live active frame was corrupted");
    require(progress_reads.load()>50,"slow live progress was not exercised");
    require(bool(worker.shutdown()),"live cleanup failed");
}
}
extern "C" int __real_socketpair(int,int,int,int[2]);
extern "C" int __wrap_socketpair(int domain,int type,int protocol,int fds[2]) {
    const auto rc=__real_socketpair(domain,type,protocol,fds);
    if (rc==0 && capture_pair) {
        capture_pair=false;
        held_peer=::fcntl(fds[1],F_DUPFD_CLOEXEC,4);
        if (held_peer<0) { ::close(fds[0]); ::close(fds[1]); return -1; }
        slow_fd.store(fds[0]);
    }
    return rc;
}
extern "C" ssize_t __real_recv(int,void*,size_t,int);
extern "C" ssize_t __wrap_recv(int fd,void* data,size_t count,int flags) {
    // Test-only throttling of real reads from our own socket. The payload is
    // already buffered; every successful read advances the real IPC stream.
    if (fd==slow_fd.load() && count>16) {
        const auto n=__real_recv(fd,data,1,flags);
        if (n>0) { progress_reads.fetch_add(1); std::this_thread::sleep_for(2ms); }
        return n;
    }
    return __real_recv(fd,data,count,flags);
}
int main(int argc,char** argv) {
    if (argc==3 && std::string_view(argv[1])=="child") return child(argv[2]);
    if (argc!=1) return 2;
    try {
        active_exit(); std::cout<<"PASS: continuously readable payload cannot starve child exit observation\n";
        active_live(); std::cout<<"PASS: live continuously progressing payload remains intact\n";
        return 0;
    } catch (const std::exception& e) { std::cerr<<"FAIL: "<<e.what()<<'\n'; return 5; }
}
