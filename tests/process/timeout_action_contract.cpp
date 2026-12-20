#include <Workers/process/configured_process_worker.hpp>
#include "protocol.hpp"
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <vector>
using namespace Workers::process;
using namespace std::chrono_literals;
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
namespace {
struct TempDir {
    fs::path path;
    TempDir() {
        auto name = (fs::temp_directory_path()/"workers-timeout-action-XXXXXX").string();
        if (!::mkdtemp(name.data())) throw std::runtime_error("mkdtemp failed");
        path = name;
    }
    ~TempDir() { std::error_code ec; fs::remove_all(path, ec); }
};
void require(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
void mark(const fs::path& path) {
    std::ofstream file(path); file.put('1');
    if (!file) throw std::runtime_error("marker write failed");
}
void await(const fs::path& path) {
    auto deadline = Clock::now()+3s;
    while (!fs::exists(path) && Clock::now()<deadline) std::this_thread::sleep_for(1ms);
    require(fs::exists(path), "child observation missing");
}
ProcessSpec spec_for(const TempDir& dir, const char* mode) {
    ProcessSpec spec; spec.legacy_request_reply = true;
    spec.executable=fs::canonical("/proc/self/exe");
    spec.arguments={"child",mode,dir.path.string()};
    spec.max_frame_size=8;
    spec.startup_timeout=3s;
    spec.request_timeout=300ms;
    spec.shutdown_timeout=1s;
    return spec;
}
constexpr IpcLimits limits{16,16,2,1};
const ByteBuffer payload{std::byte{42}};
int child(const std::string& mode,const fs::path& dir) {
    if (!detail::write_frame(3,{detail::Type::ready,0,{}},Clock::now()+3s)) return 1;
    std::vector<detail::Frame> held;
    for (;;) {
        detail::Frame frame{};
        if (!detail::read_frame(3,frame,8,Clock::now()+8s)) return 2;
        if (frame.type==detail::Type::shutdown) return 0;
        if (frame.type!=detail::Type::request) return 3;
        mark(dir/("received-"+std::to_string(frame.id)));
        if (mode=="hold") continue;
        if ((mode=="late" || mode=="duplicate") && frame.id==1) {
            held.push_back(std::move(frame)); continue;
        }
        if (mode=="two-late" && frame.id<=2) {
            held.push_back(std::move(frame));
            if (held.size()==1) continue;
            await(dir/"release");
        } else {
            if (!detail::write_frame(3,{detail::Type::response,frame.id,frame.payload},Clock::now()+3s)) return 4;
            if (frame.id!=3 && mode=="late") continue;
        }
        for (auto& pending:held) {
            if (!detail::write_frame(3,{detail::Type::response,pending.id,pending.payload},Clock::now()+3s)) return 5;
            if (mode=="duplicate" && !detail::write_frame(3,{detail::Type::response,pending.id,pending.payload},Clock::now()+3s)) return 6;
        }
        held.clear();
    }
}
void success(const Response& r,std::uint64_t id) { require(r.status && r.id==id && r.payload==payload,"successful result/correlation mismatch"); }
void timed_out(const Response& r,std::uint64_t id) { require(r.status.code==ErrorCode::request_timeout && r.id==id && r.payload.empty(),"timeout result/correlation mismatch"); }
void still_running(ConfiguredProcessWorker& w) { require(w.state()==State::running && !w.exit(),"keep-worker timeout retired worker"); }
void retired(ConfiguredProcessWorker& w) { require(w.state()==State::killed && w.exit().has_value(),"terminate timeout did not retire/reap worker"); require(bool(w.shutdown()),"cleanup failed"); }
void default_and_explicit_terminate() {
    for (bool explicit_action:{false,true}) {
        TempDir dir; ConfiguredProcessWorker w(spec_for(dir,"hold"),limits);
        require(bool(w.start()),"start failed");
        timed_out(explicit_action?w.request_with_timeout_action(payload,TimeoutAction::terminate_worker):w.request(payload),1);
        require(fs::exists(dir.path/"received-1"),"request not received"); retired(w);
    }
}
void keep_and_late_reply() {
    TempDir dir; ConfiguredProcessWorker w(spec_for(dir,"late"),limits);
    require(bool(w.start()),"start failed");
    auto result=w.request_with_timeout_action(payload,TimeoutAction::keep_worker);
    timed_out(result,1); still_running(w);
    require(fs::exists(dir.path/"received-1"),"request not received");
    success(w.request(payload),2);
    success(w.request(payload),3); // sends the late response after this reply
    success(w.request(payload),4);
    timed_out(result,1); still_running(w);
    require(bool(w.shutdown()),"shutdown failed");
}
void bounded_slots_and_recovery() {
    TempDir dir; ConfiguredProcessWorker w(spec_for(dir,"two-late"),limits);
    require(bool(w.start()),"start failed");
    auto first=std::async(std::launch::async,[&]{return w.request_with_timeout_action(payload,TimeoutAction::keep_worker);});
    await(dir.path/"received-1");
    auto second=std::async(std::launch::async,[&]{return w.request_with_timeout_action(payload,TimeoutAction::keep_worker);});
    await(dir.path/"received-2");
    timed_out(first.get(),1); timed_out(second.get(),2); still_running(w);
    auto refused=w.request(payload);
    require(refused.status.code==ErrorCode::resource_limit && refused.id==0,"timed-out work did not retain bounded slots");
    require(!fs::exists(dir.path/"received-3"),"refused work transmitted");
    mark(dir.path/"release");
    const auto deadline=Clock::now()+2s;
    do {
        auto r=w.request(payload);
        if (r.status.code!=ErrorCode::resource_limit) { success(r,3); require(bool(w.shutdown()),"shutdown failed"); return; }
        std::this_thread::sleep_for(1ms);
    } while (Clock::now()<deadline);
    throw std::runtime_error("late replies did not release reservations");
}
void shutdown_with_abandoned() {
    TempDir dir; ConfiguredProcessWorker w(spec_for(dir,"hold"),limits);
    require(bool(w.start()),"start failed");
    timed_out(w.request_with_timeout_action(payload,TimeoutAction::keep_worker),1); still_running(w);
    require(bool(w.shutdown()) && w.exit().has_value(),"shutdown with outstanding request failed");
    require(w.request(payload).status.code==ErrorCode::worker_exited,"stopped worker accepted request");
}
void invalid_and_success() {
    TempDir dir; ConfiguredProcessWorker w(spec_for(dir,"echo"),limits);
    require(bool(w.start()),"start failed");
    auto bad=w.request_with_timeout_action(payload,static_cast<TimeoutAction>(99));
    require(bad.status.code==ErrorCode::invalid_configuration && bad.id==0,"invalid timeout action accepted");
    success(w.request_with_timeout_action(payload,TimeoutAction::keep_worker),1);
    require(bool(w.shutdown()),"shutdown failed");
}
void duplicate_late_reply() {
    TempDir dir; ConfiguredProcessWorker w(spec_for(dir,"duplicate"),limits);
    require(bool(w.start()),"start failed");
    timed_out(w.request_with_timeout_action(payload,TimeoutAction::keep_worker),1); still_running(w);
    success(w.request(payload),2);
    auto deadline=Clock::now()+2s;
    while (w.state()==State::running && Clock::now()<deadline) std::this_thread::sleep_for(1ms);
    retired(w);
}
}
int main(int argc,char** argv) {
    try {
        if (argc==4 && std::string(argv[1])=="child") return child(argv[2],argv[3]);
        int failures=0;
        auto run=[&](const char* name,auto test){
            if (argc==2 && std::string(argv[1])!=name) return;
            try { test(); std::cout<<"PASS: "<<name<<'\n'; }
            catch (const std::exception& e) { ++failures; std::cerr<<"FAIL: "<<name<<": "<<e.what()<<'\n'; }
        };
        run("legacy and explicit termination",default_and_explicit_terminate);
        run("keep worker and late response",keep_and_late_reply);
        run("bounded abandoned slots and recovery",bounded_slots_and_recovery);
        run("shutdown with outstanding timed-out work",shutdown_with_abandoned);
        run("invalid action and successful response",invalid_and_success);
        run("duplicate late response rejected",duplicate_late_reply);
        return failures?5:0;
    } catch (const std::exception& e) { std::cerr<<"ERROR: "<<e.what()<<'\n'; return 1; }
}
