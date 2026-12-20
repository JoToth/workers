#include <Workers/process/process_worker.hpp>
#include "protocol.hpp"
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
int scenario(std::size_t frame_size, unsigned slots) {
    char path[]="/tmp/workers-bounded-admission-XXXXXX";
    if (!::mkdtemp(path)) return 2;
    const fs::path dir(path);
    struct Cleanup { fs::path p; ~Cleanup(){ std::error_code e; fs::remove_all(p,e); } } cleanup{dir};
    ProcessSpec spec; spec.legacy_request_reply = true;
    spec.executable=fs::canonical("/proc/self/exe");
    spec.arguments={"child",dir.string(),std::to_string(slots)};
    spec.max_frame_size=frame_size;
    spec.request_timeout=15s;
    ProcessWorker worker(spec);
    if (!worker.start()) return 3;
    const ByteBuffer payload{std::byte{42}};
    std::vector<std::future<Response>> first;
    for (unsigned i=0;i<slots;++i)
        first.push_back(std::async(std::launch::async,[&,i]{
            const ByteBuffer input{static_cast<std::byte>(i)};
            return worker.request(input);
        }));
    const auto deadline=Clock::now()+5s;
    while (!fs::exists(dir/"received") && Clock::now()<deadline) std::this_thread::sleep_for(2ms);
    if (!fs::exists(dir/"received")) { std::ofstream(dir/"release").put('1'); return 4; }
    auto second=std::async(std::launch::async,[&]{ return worker.request(payload); });
    const bool immediate=second.wait_for(2s)==std::future_status::ready;
    std::ofstream(dir/"release").put('1');
    const auto r2=second.get();
    if (!immediate || r2.status.code!=ErrorCode::resource_limit || r2.id!=0) {
        std::cerr<<"FAIL: saturated admission did not refuse before transmission\n"; return 5;
    }
    std::vector<bool> ids(slots+1);
    for (unsigned i=0;i<slots;++i) {
        const auto r=first[i].get();
        if (!r.status || r.id==0 || r.id>slots || ids[r.id] || r.payload!=ByteBuffer{static_cast<std::byte>(i)}) return 6;
        ids[r.id]=true;
    }
    if (worker.state()!=State::running) return 6;
    const auto r3=worker.request(payload);
    if (!r3.status || r3.id!=slots+1 || r3.payload!=payload) return 7;
    if (!worker.shutdown()) return 8;
    std::cout<<"PASS: frame="<<frame_size<<" slots="<<slots<<" immediate refusal, reverse correlation, recovery and shutdown\n";
    return 0;
}
int main(int argc, char** argv) {
    if (argc==4 && std::string(argv[1])=="child") return child(argv[2],std::stoul(argv[3]));
    constexpr std::size_t mib=1024u*1024u;
    for (const auto& [frame,slots]: std::vector<std::pair<std::size_t,unsigned>>{{64*mib,1},{32*mib,2},{mib,64},{128*mib,1},{1,64}})
        if (const auto result=scenario(frame,slots);result!=0) return result;
}
