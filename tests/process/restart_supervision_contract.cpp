#include "../../tests/support/legacy_request_reply_peer.hpp"
#include <Workers/process/process_pool.hpp>
#include <Workers/runtime/process_pool_supervisor.hpp>
#include <Workers/runtime/supervisor.hpp>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <thread>

using namespace Workers::process;
using namespace Workers::runtime;
using namespace std::chrono_literals;
namespace {
using Clock = std::chrono::steady_clock;
void require(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
struct TempDir {
    std::filesystem::path path;
    TempDir() {
        auto pattern = (std::filesystem::temp_directory_path()/"workers-restart-XXXXXX").string();
        auto* p = ::mkdtemp(pattern.data());
        require(p != nullptr, "mkdtemp failed"); path = p;
    }
    ~TempDir() { std::error_code ec; std::filesystem::remove_all(path, ec); }
};
std::size_t count(const std::filesystem::path& path) {
    std::ifstream input(path);
    std::size_t result=0; std::string line;
    while (std::getline(input,line)) ++result;
    return result;
}
int child(std::string_view mode, const std::filesystem::path& log) {
    const bool first = count(log)==0;
    { std::ofstream out(log,std::ios::app); out << "launch\n"; if (!out) return 4; }
    if (mode=="fail-replacement" && !first) return 17;
    LegacyRequestReplyPeer channel;
    if (!channel.start(ChildMode::basic,Clock::now()+2s)) return 3;
    if (mode!="healthy") { std::this_thread::sleep_for(20ms); return 17; }
    const auto event=channel.receive(Clock::now()+15s);
    return event.status && event.kind==ChildEventKind::shutdown ? 0 : 5;
}
ProcessSpec spec(std::string_view mode, const std::filesystem::path& log) {
    ProcessSpec s; s.legacy_request_reply = true; s.executable=std::filesystem::canonical("/proc/self/exe");
    s.arguments={"child",std::string(mode),log.string()};
    s.startup_timeout=2s; s.shutdown_timeout=500ms; return s;
}
void bounded(std::string_view mode) {
    TempDir temp;
    const auto failing=temp.path/"failing", healthy=temp.path/"healthy";
    Supervisor logical;
    const auto worker=logical.attach_worker(logical.root()).value();
    require(logical.start_worker(worker),"logical start failed");
    ProcessPool pool({spec(mode,failing),spec("healthy",healthy)});
    require(bool(pool.start()),"pool start failed");
    const auto initial=pool.slot_handle(0).value(), other=pool.slot_handle(1).value();
    ProcessPoolSupervisor supervisor(logical,worker,pool,1ms);
    const auto begin=Clock::now();
    require(bool(supervisor.start()),"supervisor start failed");
    const auto deadline=begin+8s;
    while (count(failing)<9 && Clock::now()<deadline) std::this_thread::sleep_for(5ms);
    const auto elapsed=Clock::now()-begin;
    require(count(failing)>=9,"automatic retries did not reach finite budget");
    std::this_thread::sleep_for(450ms);
    require(bool(supervisor.stop()),"supervisor stop failed");
    require(count(failing)==9,"automatic retry limit exceeded (including failed attempts)");
    require(elapsed>=750ms,"automatic attempt rate too high");
    require(count(healthy)==1 && pool.is_current(other),"healthy slot replaced");
    require(pool.is_current(initial)==(mode=="fail-replacement"),"slot generation semantics changed");
    require(bool(pool.shutdown()),"pool cleanup failed");
}
void multi_slot() {
    TempDir temp; const auto first=temp.path/"first", second=temp.path/"second";
    Supervisor logical;
    const auto worker=logical.attach_worker(logical.root()).value();
    require(logical.start_worker(worker),"logical start failed");
    ProcessPool pool({spec("crash",first),spec("crash",second)});
    require(bool(pool.start()),"multi-slot pool start failed");
    ProcessPoolSupervisor supervisor(logical,worker,pool,1ms);
    const auto begin=Clock::now();
    require(bool(supervisor.start()),"multi-slot supervisor start failed");
    const auto deadline=begin+8s;
    while (count(first)+count(second)<10 && Clock::now()<deadline) std::this_thread::sleep_for(5ms);
    const auto elapsed=Clock::now()-begin;
    require(count(first)+count(second)>=10,"multi-slot budget not reached");
    std::this_thread::sleep_for(450ms);
    require(bool(supervisor.stop()),"multi-slot supervisor stop failed");
    require(count(first)+count(second)==10,"attempt budget applied separately to slots");
    require(count(first)>1 && count(second)>1,"one crashing slot starved the other");
    require(elapsed>=750ms,"multiple slots bypassed automatic attempt interval");
    require(bool(pool.shutdown()),"multi-slot pool cleanup failed");
}
void manual_retry() {
    TempDir temp; const auto log=temp.path/"manual";
    ProcessPool pool({spec("crash",log)});
    require(bool(pool.start()),"manual pool start failed");
    const auto handle=pool.slot_handle(0).value();
    const auto deadline=Clock::now()+3s;
    while (!pool.unexpected_exit(handle) && Clock::now()<deadline) std::this_thread::sleep_for(5ms);
    require(pool.unexpected_exit(handle).has_value(),"manual child did not exit");
    require(bool(pool.supervise_once()),"explicit tick failed");
    require(!pool.is_current(handle) && count(log)==2,"explicit tick no longer replaces immediately");
    require(bool(pool.shutdown()),"manual cleanup failed");
}
}
int main(int argc,char** argv) {
    if (argc==4 && std::string_view(argv[1])=="child") return child(argv[2],argv[3]);
    if (argc != 1 && (argc != 2 || (std::string_view(argv[1])!="crash" &&
        std::string_view(argv[1])!="fail-replacement" && std::string_view(argv[1])!="multi" &&
        std::string_view(argv[1])!="manual"))) return 2;
    try {
        if (argc==1 || std::string_view(argv[1])=="crash") { bounded("crash"); std::cout << "PASS: automatic crash replacements are finite and rate limited\n"; }
        if (argc==1 || std::string_view(argv[1])=="fail-replacement") { bounded("fail-replacement"); std::cout << "PASS: failed READY attempts consume automatic budget\n"; }
        if (argc==1 || std::string_view(argv[1])=="multi") { multi_slot(); std::cout << "PASS: automatic budget and rate are shared across slots\n"; }
        if (argc==1 || std::string_view(argv[1])=="manual") { manual_retry(); std::cout << "PASS: explicit manual tick preserves immediate replacement\n"; }
        return 0;
    } catch (const std::exception& e) { std::cerr << "FAIL: " << e.what() << '\n'; return 1; }
}
