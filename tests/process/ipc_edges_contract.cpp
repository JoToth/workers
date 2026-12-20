#include <Workers/process/configured_process_worker.hpp>
#include "protocol.hpp"
#include <array>
#include <chrono>
#include <cstdlib>
#include <cstdint>
#include <utility>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <thread>

using namespace Workers::process;
using namespace std::chrono_literals;
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

struct TempDir {
    fs::path path;
    TempDir() {
        char name[] = "/tmp/workers-ipc-edges-XXXXXX";
        if (!::mkdtemp(name)) throw std::runtime_error("mkdtemp failed");
        path = name;
    }
    ~TempDir() { std::error_code ec; fs::remove_all(path, ec); }
};
void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}
bool terminal(State state) {
    return state == State::exited || state == State::crashed || state == State::killed;
}
ProcessSpec spec_for(const TempDir& dir, const char* mode) {
    ProcessSpec spec; spec.legacy_request_reply = true;
    spec.executable = fs::canonical("/proc/self/exe");
    spec.arguments = {"child", mode, dir.path.string()};
    spec.max_frame_size = 8;
    spec.startup_timeout = 3s;
    spec.request_timeout = 5s;
    spec.shutdown_timeout = 1s;
    return spec;
}
int child(const std::string& mode, const fs::path& dir) {
    std::ofstream(dir / "spawned").put('1');
    if (!detail::write_frame(3, {detail::Type::ready, 0, {}}, Clock::now()+3s)) return 1;
    for (;;) {
        detail::Frame frame{};
        if (!detail::read_frame(3, frame, 8, Clock::now()+15s)) return 2;
        if (frame.type == detail::Type::shutdown) return 0;
        if (frame.type != detail::Type::request) return 3;
        if (mode == "hold") {
            std::ofstream(dir / "received").put('1');
            // Do not respond; a graceful shutdown can still be consumed.
            continue;
        }
        if (!detail::write_frame(3, {detail::Type::response, frame.id, frame.payload}, Clock::now()+3s)) return 4;
        if (mode == "repeat") {
            const auto deadline = Clock::now()+5s;
            while (!fs::exists(dir/"collected") && Clock::now()<deadline) std::this_thread::sleep_for(2ms);
            if (!fs::exists(dir/"collected")) return 5;
            if (!detail::write_frame(3, {detail::Type::response, frame.id, {}}, Clock::now()+3s)) return 6;
            // Wait for the parent to close this invalid session.
            detail::Frame ignored{};
            (void)detail::read_frame(3, ignored, 8, Clock::now()+5s);
            return 0;
        }
    }
}
void invalid_configurations() {
    const std::array<IpcLimits, 6> invalid{{
        {0, 8, 1, 1}, {8, 0, 1, 1}, {8, 8, 0, 1}, {8, 8, 1, 0},
        {7, 8, 1, 1}, {8, 7, 1, 1}
    }};
    auto reject = [](IpcLimits limits) {
        TempDir dir;
        ConfiguredProcessWorker worker(spec_for(dir, "echo"), limits);
        require(worker.start().code == ErrorCode::invalid_configuration, "invalid limits not refused");
        require(worker.state() == State::failed && !worker.exit(), "invalid limits changed process ownership");
        require(!fs::exists(dir.path / "spawned"), "invalid limits spawned child");
    };
    for (const auto& limits : invalid) reject(limits);
    if constexpr (std::numeric_limits<std::size_t>::max() > UINT32_MAX)
        reject({8,8,1,std::numeric_limits<std::size_t>::max()});
    TempDir dir;
    auto spec = spec_for(dir, "echo");
    spec.max_frame_size = 0;
    ConfiguredProcessWorker worker(spec, {8,8,1,1});
    require(worker.start().code == ErrorCode::invalid_configuration, "zero frame size accepted");
    require(worker.state() == State::failed && !worker.exit() && !fs::exists(dir.path/"spawned"), "zero frame size spawned child");
    std::cout << "PASS: invalid configurations refused before spawn\n";
}
void boundary() {
    TempDir dir;
    ConfiguredProcessWorker worker(spec_for(dir, "echo"), {8,8,1,1});
    require(bool(worker.start()), "exact budget start failed");
    require(worker.start().code == ErrorCode::invalid_configuration && worker.state() == State::running, "repeat start mutated active worker");
    const ByteBuffer too_large(9, std::byte{1});
    const auto rejected = worker.request(too_large);
    require(rejected.status.code == ErrorCode::resource_limit && rejected.id == 0, "oversize not rejected before admission");
    const ByteBuffer exact(8, std::byte{2});
    auto response = worker.request(exact);
    require(response.status && response.id == 1 && response.payload == exact, "exact frame or correlation failed");
    response = worker.request({});
    require(response.status && response.id == 2 && response.payload.empty(), "empty frame or recovery failed");
    require(bool(worker.shutdown()), "graceful shutdown failed");
    require(terminal(worker.state()) && worker.exit().has_value(), "exit not observed");
    require(worker.request(exact).status.code == ErrorCode::worker_exited, "request accepted after shutdown");
    std::cout << "PASS: exact frame, empty frame, oversize refusal and lifecycle\n";
}
void wide_limits() {
    TempDir dir;
    constexpr auto max = std::numeric_limits<std::size_t>::max();
    ConfiguredProcessWorker worker(spec_for(dir,"echo"), {max,max,max,1});
    require(bool(worker.start()), "wide budgets start failed");
    const ByteBuffer payload(8,std::byte{3});
    const auto response=worker.request(payload);
    require(response.status && response.id==1 && response.payload==payload, "wide budgets arithmetic failed");
    require(bool(worker.shutdown()), "wide budgets shutdown failed");
    std::cout << "PASS: maximum size_t budget arithmetic without large allocation\n";
}
void timeout_case() {
    TempDir dir;
    auto spec=spec_for(dir,"hold");
    spec.request_timeout=500ms;
    ConfiguredProcessWorker worker(spec,{8,8,1,1});
    require(bool(worker.start()), "timeout worker start failed");
    const ByteBuffer payload(8,std::byte{4});
    const auto response=worker.request(payload);
    require(response.status.code==ErrorCode::request_timeout && response.id==1, "timeout category/correlation failed");
    require(fs::exists(dir.path/"received"), "child did not observe timed request");
    require(terminal(worker.state()) && worker.exit().has_value(), "timeout did not terminate/reap child");
    require(worker.request(payload).status.code==ErrorCode::worker_exited, "timeout left worker accepting work");
    require(bool(worker.shutdown()), "post-timeout shutdown failed");
    std::cout << "PASS: request timeout, terminal result and cleanup\n";
}
void shutdown_case() {
    TempDir dir;
    ConfiguredProcessWorker worker(spec_for(dir,"hold"),{8,8,1,1});
    require(bool(worker.start()), "shutdown worker start failed");
    const ByteBuffer payload(8,std::byte{5});
    auto request=std::async(std::launch::async,[&]{return worker.request(payload);});
    const auto deadline=Clock::now()+3s;
    while (!fs::exists(dir.path/"received") && Clock::now()<deadline) std::this_thread::sleep_for(2ms);
    require(fs::exists(dir.path/"received"), "shutdown fixture did not receive request");
    const auto refused=worker.request(payload);
    require(refused.status.code==ErrorCode::resource_limit && refused.id==0, "pending request not reserved");
    require(bool(worker.shutdown()), "concurrent shutdown failed");
    const auto response=request.get();
    require(response.status.code==ErrorCode::worker_exited && response.id==1, "pending request not completed by shutdown");
    require(terminal(worker.state()) && worker.exit().has_value(), "shutdown exit not observed");
    require(worker.request(payload).status.code==ErrorCode::worker_exited, "shutdown left worker accepting work");
    std::cout << "PASS: pending request, backpressure and concurrent shutdown\n";
}
void repeated_reply() {
    TempDir dir;
    ConfiguredProcessWorker worker(spec_for(dir,"repeat"),{8,8,1,1});
    require(bool(worker.start()), "repeat fixture start failed");
    const ByteBuffer payload(8,std::byte{6});
    const auto response=worker.request(payload);
    require(response.status && response.id==1 && response.payload==payload, "initial reply failed");
    std::ofstream(dir.path/"collected").put('1');
    const auto deadline=Clock::now()+3s;
    while (!terminal(worker.state()) && Clock::now()<deadline) std::this_thread::sleep_for(2ms);
    require(terminal(worker.state()) && worker.exit().has_value(), "repeated completed reply did not retire session");
    require(worker.request(payload).status.code==ErrorCode::worker_exited, "invalid session accepted more work");
    require(bool(worker.shutdown()), "invalid session cleanup failed");
    std::cout << "PASS: repeated reply after collection retired session\n";
}
int main(int argc,char** argv) {
    if (argc==4 && std::string(argv[1])=="child") return child(argv[2],argv[3]);
    try {
        invalid_configurations(); boundary(); wide_limits(); timeout_case(); shutdown_case(); repeated_reply();
        return 0;
    } catch (const std::exception& e) { std::cerr << "FAIL: " << e.what() << '\n'; return 1; }
}
