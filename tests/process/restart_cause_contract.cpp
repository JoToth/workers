#include "../../tests/support/legacy_request_reply_peer.hpp"
#include <Workers/process/process_pool.hpp>
#include <Workers/runtime/process_pool_supervisor.hpp>
#include <Workers/runtime/process_message_admission.hpp>
#include <array>
#include <chrono>
#include <cstdlib>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <unistd.h>
#include <sys/socket.h>

using namespace Workers::process;
using namespace Workers::runtime;
using namespace std::chrono_literals;
namespace {
using Clock = std::chrono::steady_clock;
void require(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
struct TempDir {
    std::filesystem::path path;
    TempDir() {
        auto pattern = (std::filesystem::temp_directory_path()/"workers-cause-XXXXXX").string();
        auto* p = ::mkdtemp(pattern.data()); require(p != nullptr,"mkdtemp failed"); path=p;
    }
    ~TempDir() { std::error_code ec; std::filesystem::remove_all(path,ec); }
};
std::size_t count(const std::filesystem::path& path) {
    std::ifstream input(path); std::size_t n=0; std::string line;
    while (std::getline(input,line)) ++n;
    return n;
}
int child(std::string_view mode,const std::filesystem::path& log) {
    const bool first=count(log)==0;
    { std::ofstream out(log,std::ios::app); out << "launch\n"; if (!out) return 4; }
    if (mode=="startup" || (mode=="retry" && !first)) return 17;
    if (!first && mode!="crash") mode="healthy";
    LegacyRequestReplyPeer ch;
    if (!ch.start(ChildMode::basic,Clock::now()+2s)) return 3;
    if (mode=="signal") { std::this_thread::sleep_for(40ms); std::raise(SIGTERM); return 7; }
    if (mode=="clean" || mode=="crash" || mode=="retry") {
        std::this_thread::sleep_for(40ms); return mode=="clean" ? 0 : 17;
    }
    if (mode=="protocol" || mode=="bad-header" || mode=="oversized" || mode=="unsolicited") {
        // Test fixture only: a second READY is forbidden after startup.
        std::this_thread::sleep_for(40ms);
        std::array<unsigned char,16> header{1,0,1,0};
        if (mode=="bad-header") header[0]=99;
        if (mode=="oversized") { header[2]=3; header[6]=0x20; }
        if (mode=="unsolicited") { header[2]=3; header[8]=42; }
        if (::send(3,header.data(),header.size(),MSG_NOSIGNAL)!=static_cast<ssize_t>(header.size())) return 5;
        std::this_thread::sleep_for(4s); return 6;
    }
    if (mode=="transport") {
        std::this_thread::sleep_for(40ms);
        (void)::shutdown(3,SHUT_RDWR);
        std::this_thread::sleep_for(4s); return 6;
    }
    const auto event=ch.receive(Clock::now()+8s);
    if (event.status && event.kind==ChildEventKind::shutdown) return 0;
    if (mode=="timeout" && event.status && event.kind==ChildEventKind::request) {
        std::this_thread::sleep_for(4s); return 6;
    }
    return 5;
}
ProcessSpec spec(std::string_view mode,const std::filesystem::path& log) {
    ProcessSpec s; s.legacy_request_reply = true; s.executable=std::filesystem::canonical("/proc/self/exe");
    s.arguments={"child",std::string(mode),log.string()};
    s.startup_timeout=2s; s.shutdown_timeout=500ms; s.request_timeout=100ms; return s;
}
void await_exit(ProcessPool& pool,ProcessPool::SlotHandle handle) {
    const auto deadline=Clock::now()+3s;
    while (!pool.unexpected_exit(handle) && Clock::now()<deadline) std::this_thread::sleep_for(5ms);
    require(pool.unexpected_exit(handle).has_value(),"no terminal kernel status");
}
void suppressed(std::string_view mode) {
    TempDir temp; const auto log=temp.path/"slot";
    Supervisor logical; const auto worker=logical.attach_worker(logical.root()).value();
    require(logical.start_worker(worker),"logical start");
    ProcessPool pool({spec(mode,log)}); require(bool(pool.start()),"pool start");
    const auto handle=pool.slot_handle(0).value();
    if (mode=="timeout") {
        DomainTree tree; auto sender=tree.create_child(tree.root()).value();
        auto target=tree.create_child(tree.root()).value(); auto owner=tree.attach_worker(sender).value();
        ProcessPoolMessageAdmission admission(tree,pool,0,{sender,owner},1,{{sender,target}});
        require(!admission.request_and_deliver(target,"timeout",{},[](const auto&,const auto&){}),"unexpected response");
    }
    await_exit(pool,handle);
    const auto expected = mode=="clean" ? RestartCause::clean_exit : mode=="protocol" ? RestartCause::protocol_violation
        : mode=="timeout" ? RestartCause::parent_requested_termination : RestartCause::transport_failure;
    require(pool.restart_cause(handle)==expected,"wrong recorded restart cause");
    const auto raw=pool.unexpected_exit(handle).value();
    if (mode=="clean") require(raw.kind==ExitKind::exited && raw.exit_code==0,"clean kernel status changed");
    else require(raw.kind==ExitKind::terminated_by_parent && raw.signal==9,"retirement kernel status changed");
    ProcessPoolSupervisor monitor(logical,worker,pool,1ms);
    require(bool(monitor.start()),"monitor start");
    std::this_thread::sleep_for(550ms);
    require(bool(monitor.stop()),"monitor stop");
    require(count(log)==1 && pool.is_current(handle),"non-crash automatically replaced");
    // Explicit recovery remains available for an observed terminal slot.
    require(bool(pool.supervise_once()),"manual replacement denied");
    require(count(log)==2 && !pool.is_current(handle) && !pool.restart_cause(handle),"manual generation not changed");
    require(bool(pool.shutdown()),"pool cleanup");
}
void direct_causes() {
    TempDir temp;
    ProcessWorker failed(spec("startup",temp.path/"failed"));
    require(failed.restart_cause()==RestartCause::none,"created cause");
    require(!failed.start(),"startup unexpectedly succeeded");
    require(failed.state()==State::failed && failed.restart_cause()==RestartCause::startup_failure,"startup failure misclassified");
    require(failed.exit().has_value(),"startup kernel status lost");
    auto missing=spec("startup",temp.path/"missing"); missing.executable=temp.path/"does-not-exist";
    ProcessWorker absent(missing); require(!absent.start() && !absent.exit() && absent.restart_cause()==RestartCause::startup_failure,"spawn failure misclassified");
    ProcessWorker healthy(spec("healthy",temp.path/"healthy")); require(bool(healthy.start()),"healthy startup");
    require(healthy.state()==State::running && healthy.restart_cause()==RestartCause::none,"live cause");
    require(bool(healthy.shutdown()),"graceful shutdown");
    require(healthy.restart_cause()==RestartCause::parent_requested_termination && healthy.exit() && healthy.exit()->exit_code==0,"graceful parent retirement misclassified");
    ProcessWorker crash(spec("crash",temp.path/"crash")); require(bool(crash.start()),"crash startup");
    const auto end=Clock::now()+3s; while (!crash.exit() && Clock::now()<end) std::this_thread::sleep_for(5ms);
    require(crash.exit() && crash.exit()->exit_code==17 && crash.restart_cause()==RestartCause::crash,"nonzero kernel exit misclassified");
    ProcessWorker signaled(spec("signal",temp.path/"signal")); require(bool(signaled.start()),"signal startup");
    const auto signal_end=Clock::now()+3s; while (!signaled.exit() && Clock::now()<signal_end) std::this_thread::sleep_for(5ms);
    require(signaled.exit() && signaled.exit()->kind==ExitKind::signaled && signaled.exit()->signal==SIGTERM && signaled.restart_cause()==RestartCause::crash,"signal misclassified");
}
void protocol_paths() {
    TempDir temp;
    for (const auto mode:{"bad-header","oversized","unsolicited"}) {
        ProcessWorker worker(spec(mode,temp.path/mode)); require(bool(worker.start()),"protocol fixture startup");
        auto end=Clock::now()+3s; while (!worker.exit() && Clock::now()<end) std::this_thread::sleep_for(5ms);
        require(worker.exit() && worker.restart_cause()==RestartCause::protocol_violation,"framing or correlation violation misclassified");
    }
}
void retry() {
    TempDir temp; const auto log=temp.path/"retry";
    Supervisor logical; auto worker=logical.attach_worker(logical.root()).value(); require(logical.start_worker(worker),"logical start");
    ProcessPool pool({spec("retry",log)}); require(bool(pool.start()),"retry pool startup"); auto handle=pool.slot_handle(0).value();
    await_exit(pool,handle); require(pool.restart_cause(handle)==RestartCause::crash,"original crash lost");
    ProcessPoolSupervisor monitor(logical,worker,pool,1ms); auto begin=Clock::now(); require(bool(monitor.start()),"monitor start");
    auto end=begin+8s; while(count(log)<9 && Clock::now()<end) std::this_thread::sleep_for(5ms);
    require(count(log)==9 && Clock::now()-begin>=1400ms,"startup retries did not obey longer interval or budget");
    std::this_thread::sleep_for(400ms); require(bool(monitor.stop()),"monitor stop");
    require(count(log)==9 && pool.is_current(handle) && pool.restart_cause(handle)==RestartCause::crash,"startup failures lost original lifetime or exceeded budget");
    require(bool(pool.shutdown()),"retry cleanup");
}
void storm(std::string_view mode) {
    TempDir temp; const auto log=temp.path/"clean";
    ProcessPool pool({spec(mode,log)},RestartStormGuard{1,10s});
    require(bool(pool.start()),"storm pool start");
    auto handle=pool.slot_handle(0).value(); await_exit(pool,handle);
    require(bool(pool.supervise_once()),"clean exit incorrectly charged as crash");
    require(count(log)==2 && !pool.is_current(handle),"manual clean replacement denied");
    require(bool(pool.shutdown()),"storm cleanup");
}
void crash_storm() {
    TempDir temp; const auto log=temp.path/"crash";
    ProcessPool pool({spec("crash",log)},RestartStormGuard{2,10s}); require(bool(pool.start()),"storm startup");
    auto first=pool.slot_handle(0).value(); await_exit(pool,first);
    require(bool(pool.supervise_once()),"first crash not recovered");
    auto second=pool.slot_handle(0).value(); await_exit(pool,second);
    require(pool.supervise_once().code==ErrorCode::resource_limit,"crash storm not latched");
    require(pool.supervise_once().code==ErrorCode::resource_limit && count(log)==2,"storm latch reopened");
    require(bool(pool.shutdown()),"storm cleanup");
}
}
int main(int argc,char** argv) {
    if (argc==4 && std::string_view(argv[1])=="child") return child(argv[2],argv[3]);
    if (argc>2) return 2;
    try {
        const std::string_view selected=argc==2?argv[1]:"all";
        for (const auto mode:{"clean","protocol","timeout","transport"}) {
            if (selected=="all" || selected==mode) {
                suppressed(mode); std::cout << "PASS: automatic suppression and explicit recovery: " << mode << '\n';
            }
        }
        if (selected=="all" || selected=="storm") { storm("clean"); storm("protocol"); crash_storm(); std::cout<<"PASS: crash storm counts only genuine crashes and remains latched\n"; }
        if (selected=="all" || selected=="direct") { direct_causes(); std::cout<<"PASS: direct cause and kernel status discrimination\n"; }
        if (selected=="all" || selected=="protocol-paths") { protocol_paths(); std::cout<<"PASS: framing and correlation cause discrimination\n"; }
        if (selected=="all" || selected=="retry") { retry(); std::cout<<"PASS: startup failure retry delay and finite budget\n"; }
        return 0;
    } catch (const std::exception& e) { std::cerr<<"FAIL: "<<e.what()<<'\n'; return 1; }
}
