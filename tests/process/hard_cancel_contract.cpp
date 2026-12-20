#include <Workers/process/configured_process_worker.hpp>
#include "protocol.hpp"
#include <barrier>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <stdexcept>
#include <thread>

using namespace Workers::process;
using namespace std::chrono_literals;
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
namespace {
struct TempDir {
    fs::path path;
    TempDir() {
        char name[] = "/tmp/workers-hard-cancel-XXXXXX";
        if (!::mkdtemp(name)) throw std::runtime_error("mkdtemp failed");
        path = name;
    }
    ~TempDir() { std::error_code ec; fs::remove_all(path, ec); }
};
void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}
void mark(const fs::path& path) {
    std::ofstream file(path);
    file.put('1');
    if (!file) throw std::runtime_error("marker write failed");
}
void await(const fs::path& path) {
    const auto deadline = Clock::now() + 2s;
    while (!fs::exists(path) && Clock::now() < deadline) std::this_thread::sleep_for(1ms);
    require(fs::exists(path), "child observation missing");
}
ProcessSpec spec_for(const TempDir& dir, const char* mode) {
    ProcessSpec spec; spec.legacy_request_reply = true;
    spec.executable = fs::canonical("/proc/self/exe");
    spec.arguments = {"child", mode, dir.path.string()};
    spec.max_frame_size = 8;
    spec.startup_timeout = 3s;
    spec.request_timeout = 3s;
    spec.shutdown_timeout = 1s;
    return spec;
}
constexpr IpcLimits limits{16, 16, 2, 1};
const ByteBuffer payload{std::byte{42}};
int child(const std::string& mode, const fs::path& dir) {
    if (!detail::write_frame(3, {detail::Type::ready, 0, {}}, Clock::now()+3s)) return 1;
    for (;;) {
        detail::Frame frame{};
        if (!detail::read_frame(3, frame, 8, Clock::now()+8s)) return 2;
        if (frame.type == detail::Type::shutdown) return 0;
        if (frame.type != detail::Type::request) return 3;
        mark(dir / ("received-" + std::to_string(frame.id)));
        if (mode == "hold") continue;
        if (mode == "race" && frame.id == 1) await(dir / "release");
        if (!detail::write_frame(3, {detail::Type::response, frame.id, frame.payload}, Clock::now()+3s)) return 4;
    }
}
void expect_success(const Response& response, std::uint64_t id) {
    require(response.status && response.id == id && response.payload == payload, "successful result/correlation mismatch");
}
void expect_cancelled(const Response& response, std::uint64_t id) {
    require(response.status.code == ErrorCode::request_cancelled && response.id == id && response.payload.empty(), "cancellation result/correlation mismatch");
}
void expect_retired(ConfiguredProcessWorker& worker) {
    require(worker.state() == State::killed && worker.exit().has_value(), "cancelled worker not terminated/reaped");
    require(worker.request(payload).status.code == ErrorCode::worker_exited, "retired worker accepted another request");
    require(bool(worker.shutdown()), "retired worker cleanup failed");
}
void pre_cancel() {
    TempDir dir;
    ConfiguredProcessWorker worker(spec_for(dir,"echo"), limits);
    require(bool(worker.start()), "start failed");
    std::stop_source source;
    source.request_stop();
    expect_cancelled(worker.request_with_hard_cancel(payload,source.get_token()), 0);
    require(worker.state() == State::running && !worker.exit(), "pre-cancelled request retired worker");
    require(!fs::exists(dir.path/"received-1"), "pre-cancelled request transmitted");
    expect_success(worker.request(payload), 1);
    require(bool(worker.shutdown()), "shutdown failed");
}
void admitted_cancel() {
    TempDir dir;
    ConfiguredProcessWorker worker(spec_for(dir,"hold"), limits);
    require(bool(worker.start()), "start failed");
    std::stop_source source;
    auto first = std::async(std::launch::async,[&]{return worker.request_with_hard_cancel(payload,source.get_token());});
    await(dir.path/"received-1");
    auto other = std::async(std::launch::async,[&]{return worker.request(payload);});
    await(dir.path/"received-2");
    require(worker.request(payload).status.code == ErrorCode::resource_limit, "other request not admitted");
    require(source.request_stop(), "first cancellation signal failed");
    expect_cancelled(first.get(),1);
    auto second = other.get();
    require(second.status.code == ErrorCode::worker_exited && second.id == 2 && second.payload.empty(), "unrelated pending request not retired with worker");
    expect_retired(worker);
}
void completed_first() {
    TempDir dir;
    ConfiguredProcessWorker worker(spec_for(dir,"echo"), limits);
    require(bool(worker.start()), "start failed");
    std::stop_source source;
    auto response = worker.request_with_hard_cancel(payload,source.get_token());
    expect_success(response,1);
    require(source.request_stop(), "stop signal failed");
    require(worker.state() == State::running && !worker.exit(), "post-completion cancellation retired worker");
    expect_success(worker.request(payload),2);
    require(bool(worker.shutdown()), "shutdown failed");
}
void racing_completion() {
    for (int i=0; i<16; ++i) {
        TempDir dir;
        ConfiguredProcessWorker worker(spec_for(dir,"race"), limits);
        require(bool(worker.start()), "race start failed");
        std::stop_source source;
        auto first = std::async(std::launch::async,[&]{return worker.request_with_hard_cancel(payload,source.get_token());});
        await(dir.path/"received-1");
        std::barrier gate(2);
        auto cancel = std::async(std::launch::async,[&]{gate.arrive_and_wait(); return source.request_stop();});
        gate.arrive_and_wait();
        mark(dir.path/"release");
        require(cancel.get(), "race stop signal failed");
        auto response = first.get();
        if (response.status) {
            expect_success(response,1);
            expect_success(worker.request(payload),2);
            require(bool(worker.shutdown()), "race success shutdown failed");
        } else {
            expect_cancelled(response,1);
            expect_retired(worker);
        }
    }
}
void timeout_distinct() {
    TempDir dir;
    auto spec = spec_for(dir,"hold");
    spec.request_timeout = 500ms;
    ConfiguredProcessWorker worker(spec,limits);
    require(bool(worker.start()), "start failed");
    std::stop_source source;
    auto response = worker.request_with_hard_cancel(payload,source.get_token());
    require(response.status.code == ErrorCode::request_timeout && response.id == 1, "timeout not distinct from cancellation");
    require(fs::exists(dir.path/"received-1"), "timeout request not observed");
    expect_retired(worker);
}
void shutdown_race() {
    for (int i=0; i<8; ++i) {
        TempDir dir;
        ConfiguredProcessWorker worker(spec_for(dir,"hold"), limits);
        require(bool(worker.start()), "start failed");
        std::stop_source source;
        auto request = std::async(std::launch::async,[&]{return worker.request_with_hard_cancel(payload,source.get_token());});
        await(dir.path/"received-1");
        std::barrier gate(2);
        auto stop = std::async(std::launch::async,[&]{gate.arrive_and_wait(); return worker.shutdown();});
        gate.arrive_and_wait();
        source.request_stop();
        require(bool(stop.get()), "concurrent shutdown failed");
        auto response = request.get();
        require(response.id == 1 && response.payload.empty() && (response.status.code == ErrorCode::worker_exited || response.status.code == ErrorCode::request_cancelled), "invalid shutdown/cancellation result");
        require(worker.exit().has_value(), "shutdown race child not reaped");
        require(worker.request(payload).status.code == ErrorCode::worker_exited, "shutdown race accepted new work");
    }
}
} // namespace
int main(int argc,char** argv) {
    try {
        if (argc==4 && std::string(argv[1])=="child") return child(argv[2],argv[3]);
        int failures=0;
        const auto run = [&](const char* name, auto test) {
            if (argc==2 && std::string(argv[1])!=name) return;
            try { test(); std::cout << "PASS: " << name << '\n'; }
            catch (const std::exception& e) { ++failures; std::cerr << "FAIL: " << name << ": " << e.what() << '\n'; }
        };
        run("pre-cancel no admission",pre_cancel);
        run("admitted cancellation and peer cleanup",admitted_cancel);
        run("completed result remains successful",completed_first);
        run("completion and cancellation race",racing_completion);
        run("timeout remains distinct",timeout_distinct);
        run("shutdown and cancellation race",shutdown_race);
        return failures ? 5 : 0;
    } catch (const std::exception& e) { std::cerr << "ERROR: " << e.what() << '\n'; return 1; }
}
