#include <Workers/process/process_worker.hpp>
#include "protocol.hpp"
#if __has_include(<Workers/process/configured_process_worker.hpp>)
#include <Workers/process/configured_process_worker.hpp>
#define WORKERS_CONFIGURED_IPC_TEST 1
#endif
#include <array>
#include <memory>
#include <cerrno>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <thread>
#include <unistd.h>
#include <cstdlib>
#include <utility>
#include <vector>

using namespace Workers::process;
using namespace std::chrono_literals;
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
struct RequestedLimits { std::size_t outbound, inbound, count, handshake; };
// Test the real legacy runtime when the additive API has not yet been delivered.
#ifdef WORKERS_CONFIGURED_IPC_TEST
using Worker = ConfiguredProcessWorker;
std::unique_ptr<Worker> make_worker(ProcessSpec spec, RequestedLimits l) {
    IpcLimits limits;
    limits.max_queued_outbound_bytes=l.outbound;
    limits.max_queued_inbound_bytes=l.inbound;
    limits.max_in_flight_requests=l.count;
    limits.max_handshake_size=l.handshake;
    return std::make_unique<Worker>(std::move(spec),limits);
}
#else
using Worker = ProcessWorker;
std::unique_ptr<Worker> make_worker(ProcessSpec spec, RequestedLimits) {
    return std::make_unique<Worker>(std::move(spec));
}
#endif


// A real child signals after consuming the admitted requests, then waits for the
// test to release it. No sleep-based assumption about admission is needed.
int child(const fs::path& dir, unsigned slots) {
    if (!detail::write_frame(3, {detail::Type::ready, 0, {}}, Clock::now()+2s)) return 1;
    std::vector<detail::Frame> held;
    for (unsigned i=0;i<slots;++i) {
        detail::Frame frame{};
        if (!detail::read_frame(3, frame, 1024, Clock::now()+15s) || frame.type!=detail::Type::request) return 2;
        held.push_back(std::move(frame));
    }
    std::ofstream(dir/"received").put('1');
    const auto deadline=Clock::now()+10s;
    while (!fs::exists(dir/"release") && Clock::now()<deadline)
        std::this_thread::sleep_for(2ms);
    if (!fs::exists(dir/"release")) return 4;
    for (auto it=held.rbegin();it!=held.rend();++it)
        if (!detail::write_frame(3, {detail::Type::response,it->id,std::move(it->payload)}, Clock::now()+2s)) return 5;
    for (;;) {
        detail::Frame frame{};
        if (!detail::read_frame(3, frame, 1024, Clock::now()+10s)) return 2;
        if (frame.type==detail::Type::shutdown) return 0;
        if (frame.type!=detail::Type::request) return 3;
        if (!detail::write_frame(3, {detail::Type::response, frame.id, std::move(frame.payload)}, Clock::now()+2s)) return 5;
    }
}
int scenario(const char* label, RequestedLimits limits, unsigned slots) {
    char path[]="/tmp/workers-bounded-admission-XXXXXX";
    if (!::mkdtemp(path)) return 2;
    const fs::path dir(path);
    struct Cleanup { fs::path p; ~Cleanup(){ std::error_code e; fs::remove_all(p,e); } } cleanup{dir};
    ProcessSpec spec; spec.legacy_request_reply = true;
    spec.executable=fs::canonical("/proc/self/exe");
    spec.arguments={"child",dir.string(),std::to_string(slots)};
    spec.max_frame_size=1024;
    spec.request_timeout=15s;
    auto worker=make_worker(spec,limits);
    if (!worker->start()) return 3;
    const ByteBuffer payload(1024,std::byte{42});
    std::vector<std::future<Response>> first;
    for (unsigned i=0;i<slots;++i)
        first.push_back(std::async(std::launch::async,[&,i]{
            const ByteBuffer input(1024,static_cast<std::byte>(i));
            return worker->request(input);
        }));
    const auto deadline=Clock::now()+5s;
    while (!fs::exists(dir/"received") && Clock::now()<deadline) std::this_thread::sleep_for(2ms);
    if (!fs::exists(dir/"received")) { std::ofstream(dir/"release").put('1'); return 4; }
    auto second=std::async(std::launch::async,[&]{ return worker->request(payload); });
    const bool immediate=second.wait_for(1s)==std::future_status::ready;
    std::ofstream(dir/"release").put('1');
    const auto r2=second.get();
    const bool desired=immediate && r2.status.code==ErrorCode::resource_limit && r2.id==0;
    const bool historical=!immediate && r2.status && r2.id==slots+1 && r2.payload==payload;
    if (!desired && !historical) return 9;
    std::vector<bool> ids(slots+1);
    for (unsigned i=0;i<slots;++i) {
        const auto r=first[i].get();
        if (!r.status || r.id==0 || r.id>slots || ids[r.id] || r.payload!=ByteBuffer(1024,static_cast<std::byte>(i))) return 6;
        ids[r.id]=true;
    }
    if (worker->state()!=State::running) return 6;
    const auto r3=worker->request(payload);
    if (!r3.status || r3.id!=slots+(desired?1:2) || r3.payload!=payload) return 7;
    if (!worker->shutdown()) return 8;
    if (historical) {
        std::cout<<"FAIL: "<<label<<" limit not enforced; excess request was transmitted and answered\n";
        return 5;
    }
    std::cout<<"PASS: "<<label<<" limit; immediate refusal, correlation, recovery and shutdown\n";
    return 0;
}
// An incomplete, bounded READY frame fixture: an announced 64-byte payload
// exceeds the requested 16-byte ceiling, but not the old 4096-byte ceiling.
int handshake_child(const fs::path& dir) {
    const std::array<std::byte,detail::header_size> header{
        std::byte{1},std::byte{0},std::byte{1},std::byte{0},std::byte{64}};
    std::size_t sent=0;
    while (sent<header.size()) {
        const auto n=::write(3,header.data()+sent,header.size()-sent);
        if (n<0 && errno==EINTR) continue;
        if (n<=0) return 1;
        sent+=static_cast<std::size_t>(n);
    }
    std::ofstream(dir/"header").put('1');
    std::this_thread::sleep_for(8s);
    return 2;
}
int handshake() {
    char path[]="/tmp/workers-ipc-handshake-XXXXXX";
    if (!::mkdtemp(path)) return 2;
    const fs::path dir(path);
    struct Cleanup { fs::path p; ~Cleanup(){ std::error_code e; fs::remove_all(p,e); } } cleanup{dir};
    ProcessSpec spec; spec.legacy_request_reply = true;
    spec.executable=fs::canonical("/proc/self/exe");
    spec.arguments={"handshake-child",dir.string()};
    spec.max_frame_size=1024;
    spec.startup_timeout=3s;
    auto worker=make_worker(spec,{8192,8192,8,16});
    const auto result=worker->start();
    if (worker->state()!=State::failed || !worker->exit()) return 2;
    if (result.code==ErrorCode::startup_timeout && fs::exists(dir/"header")) {
        std::cout<<"FAIL: handshake limit not enforced; oversized announced payload timed out\n";
        return 5;
    }
    if (result.code==ErrorCode::handshake_failed && result.diagnostic=="received oversized frame") {
        std::cout<<"PASS: handshake limit; oversized announced payload refused and child reaped\n";
        return 0;
    }
    return 2;
}
int main(int argc, char** argv) {
    if (argc==4 && std::string(argv[1])=="child") return child(argv[2],std::stoul(argv[3]));
    if (argc==3 && std::string(argv[1])=="handshake-child") return handshake_child(argv[2]);
#ifdef WORKERS_CONFIGURED_IPC_TEST
    std::cout<<"API: configured IPC\n";
#else
    std::cout<<"API: historical implicit IPC limits\n";
#endif
    const std::array<int,4> results{
        scenario("in-flight count",{8192,8192,1,4096},1),
        scenario("outbound bytes",{2048,8192,8,4096},2),
        scenario("inbound bytes",{8192,3072,8,4096},3),
        handshake()};
    for (const int result:results) if (result!=0 && result!=5) {
        std::cerr<<"ERROR: unexpected contract outcome "<<result<<'\n'; return 2;
    }
    for (const int result:results) if (result!=0) return 5;
    return 0;
}
