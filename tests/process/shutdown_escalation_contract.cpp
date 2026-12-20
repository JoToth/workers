#include <Workers/process/cooperative_process_worker.hpp>
#include "protocol.hpp"
#include <chrono>
#include <csignal>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <unistd.h>

using namespace Workers::process;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
namespace {
void require(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
void on_term(int) { ::_exit(23); }
int child(std::string_view mode, bool cooperative) {
    struct sigaction action{};
    action.sa_handler = mode == "ignore" ? SIG_IGN : mode == "handle" ? on_term : SIG_DFL;
    if (::sigemptyset(&action.sa_mask) != 0 || ::sigaction(SIGTERM, &action, nullptr) != 0) return 1;
    sigset_t unblock;
    if (::sigemptyset(&unblock) != 0 || ::sigaddset(&unblock,SIGTERM) != 0 ||
        ::sigprocmask(SIG_UNBLOCK,&unblock,nullptr) != 0) return 2;
    ByteBuffer ready;
    if (cooperative) ready.push_back(detail::cooperative_ready);
    if (!detail::write_frame(3,{detail::Type::ready,0,ready},Clock::now()+3s)) return 3;
    detail::Frame frame{};
    if (!detail::read_frame(3,frame,8,Clock::now()+5s) || frame.type!=detail::Type::shutdown || frame.id!=0 || !frame.payload.empty()) return 4;
    if (mode == "graceful") return 0;
    // Only the test's own child waits here; the runtime owns its termination.
    for (;;) ::pause();
}
ProcessSpec spec_for(const char* mode, bool cooperative=false) {
    ProcessSpec spec; spec.legacy_request_reply = true;
    spec.executable=std::filesystem::canonical("/proc/self/exe");
    spec.arguments={"child",mode,cooperative?"cooperative":"legacy"};
    spec.max_frame_size=8;
    spec.startup_timeout=3s;
    spec.shutdown_timeout=100ms;
    return spec;
}
constexpr IpcLimits limits{16,16,2,1};
template<class Worker>
Status escalate(Worker& worker, std::chrono::milliseconds grace) {
#ifdef WORKERS_R03D_BASELINE_REPLAY
    (void)grace;
    return worker.shutdown();
#else
    return worker.shutdown_with_escalation(grace);
#endif
}
template<class Worker>
void check_signal(Worker& worker, int signal) {
    const auto exit=worker.exit();
    require(worker.state()==State::killed && exit && exit->kind==ExitKind::terminated_by_parent &&
            exit->signal==signal && !exit->exit_code,"wrong parent-termination result");
    require(bool(worker.shutdown()),"repeated shutdown failed");
    require(worker.exit()->signal==signal,"terminal exit changed");
}
void graceful() {
    ProcessWorker worker(spec_for("graceful"));
    require(bool(worker.start()),"start failed");
    require(bool(escalate(worker,1s)),"graceful shutdown failed");
    const auto exit=worker.exit();
    require(worker.state()==State::exited && exit && exit->kind==ExitKind::exited && exit->exit_code==0 && !exit->signal,"wrong graceful exit");
}
void default_term() {
    ProcessWorker worker(spec_for("default"));
    require(bool(worker.start()),"start failed");
    require(escalate(worker,1s).code==ErrorCode::shutdown_timeout,"missing graceful timeout");
    check_signal(worker,SIGTERM);
}
void handled_term() {
    ConfiguredProcessWorker worker(spec_for("handle"),limits);
    require(bool(worker.start()),"start failed");
    require(escalate(worker,1s).code==ErrorCode::shutdown_timeout,"missing graceful timeout");
    const auto exit=worker.exit();
    require(worker.state()==State::exited && exit && exit->kind==ExitKind::exited && exit->exit_code==23 && !exit->signal,"handled TERM did not preserve actual exit code");
    require(bool(worker.shutdown()),"repeated shutdown failed");
}
void ignored_term() {
    CooperativeProcessWorker worker(spec_for("ignore",true),limits);
    require(bool(worker.start()),"start failed");
    const auto start=Clock::now();
    require(escalate(worker,100ms).code==ErrorCode::shutdown_timeout,"missing graceful timeout");
    require(Clock::now()-start>=190ms,"TERM grace was skipped");
    check_signal(worker,SIGKILL);
}
void legacy_and_zero() {
    for (bool explicit_zero:{false,true}) {
        ProcessWorker worker(spec_for("handle"));
        require(bool(worker.start()),"start failed");
        auto status=explicit_zero?escalate(worker,0ms):worker.shutdown();
        require(status.code==ErrorCode::shutdown_timeout,"missing legacy timeout");
        check_signal(worker,SIGKILL);
    }
}
void invalid_and_not_started() {
    ProcessWorker worker(spec_for("graceful"));
    require(escalate(worker,-1ms).code==ErrorCode::invalid_configuration,"negative grace accepted");
    require(escalate(worker,1h+1ms).code==ErrorCode::invalid_configuration,"excessive grace accepted");
    require(bool(escalate(worker,1s)) && worker.state()==State::created && !worker.exit(),"unstarted worker changed");
    require(bool(worker.start()),"start failed after validation");
    require(escalate(worker,-1ms).code==ErrorCode::invalid_configuration && worker.state()==State::running,"invalid grace mutated live worker");
    require(bool(worker.shutdown()),"normal cleanup failed");
}
}
int main(int argc,char** argv) {
    if (argc==4 && std::string_view(argv[1])=="child") return child(argv[2],std::string_view(argv[3])=="cooperative");
    try {
        if (argc==2 && std::string_view(argv[1])=="term-only") { default_term(); return 0; }
        if (argc!=1) return 2;
        graceful(); std::cout<<"PASS: graceful shutdown does not escalate\n";
        default_term(); std::cout<<"PASS: graceful deadline then TERM\n";
        handled_term(); std::cout<<"PASS: TERM handler exit code preserved\n";
        ignored_term(); std::cout<<"PASS: TERM grace then mandatory hard cleanup\n";
        legacy_and_zero(); std::cout<<"PASS: legacy and explicit zero grace\n";
        invalid_and_not_started(); std::cout<<"PASS: invalid grace refused without mutation\n";
        return 0;
    } catch (const std::exception& e) { std::cerr<<"FAIL: "<<e.what()<<'\n'; return 5; }
}
