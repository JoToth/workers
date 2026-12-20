#include <Workers/process/configured_process_worker.hpp>
#include "protocol.hpp"
#include <atomic>
#include <chrono>
#include <filesystem>
#include <future>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <sys/socket.h>

using namespace Workers::process;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
namespace {
// This rendezvous exists only in the test binary. The actual request is
// transmitted over the runtime's local socket; the caller cannot collect
// either response until the test releases the real send() return boundary.
std::atomic<bool> armed{false}, paused{false}, released{false}, expired{false};
void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}
bool terminal(State state) {
    return state == State::exited || state == State::crashed || state == State::killed;
}
}
extern "C" ssize_t __real_send(int, const void*, size_t, int);
extern "C" ssize_t __wrap_send(int fd, const void* bytes, size_t count, int flags) {
    const auto n = __real_send(fd, bytes, count, flags);
    const auto* p = static_cast<const std::byte*>(bytes);
    if (count == detail::header_size && n == static_cast<ssize_t>(count) &&
        p[0] == std::byte{1} && p[1] == std::byte{0} &&
        p[2] == std::byte{2} && p[3] == std::byte{0} && armed.exchange(false)) {
        paused.store(true);
        const auto limit = Clock::now() + 4s;
        while (!released.load() && Clock::now() < limit) std::this_thread::sleep_for(1ms);
        if (!released.load()) expired.store(true);
    }
    return n;
}
namespace {
int child() {
    if (!detail::write_frame(3, {detail::Type::ready, 0, {}}, Clock::now()+2s)) return 1;
    detail::Frame request{};
    if (!detail::read_frame(3, request, 8, Clock::now()+4s) ||
        request.type != detail::Type::request || request.id != 1 || !request.payload.empty()) return 2;
    if (!detail::write_frame(3, {detail::Type::response, request.id, {std::byte{41}}}, Clock::now()+2s)) return 3;
    if (!detail::write_frame(3, {detail::Type::response, request.id, {std::byte{99}}}, Clock::now()+2s)) return 4;
    // Stay alive so normal child exit cannot account for session retirement.
    std::this_thread::sleep_for(8s);
    return 5;
}
void run_case() {
    ProcessSpec spec; spec.legacy_request_reply = true;
    spec.executable = std::filesystem::canonical("/proc/self/exe");
    spec.arguments = {"child"};
    spec.max_frame_size = 8;
    spec.startup_timeout = 2s;
    spec.request_timeout = 6s;
    spec.shutdown_timeout = 1s;
    ConfiguredProcessWorker worker(std::move(spec), {8,8,1,1});
    require(bool(worker.start()), "start failed");
    paused.store(false); released.store(false); expired.store(false); armed.store(true);
    auto response = std::async(std::launch::async, [&] { return worker.request({}); });
    // On any assertion failure release the writer before future destruction.
    struct Release { ~Release() { released.store(true); armed.store(false); } } release;
    const auto pause_deadline = Clock::now()+2s;
    while (!paused.load() && Clock::now()<pause_deadline) std::this_thread::sleep_for(1ms);
    require(paused.load(), "request writer rendezvous missing");
    const auto deadline = Clock::now()+1s;
    while (!terminal(worker.state()) && Clock::now()<deadline) std::this_thread::sleep_for(1ms);
    require(worker.state()==State::killed && worker.exit().has_value(), "duplicate before collection did not retire live session");
    require(!released.load() && !expired.load() && response.wait_for(0ms)==std::future_status::timeout,
            "caller collected before duplicate handling");
    released.store(true);
    const auto first = response.get();
    require(!expired.load(), "writer rendezvous expired");
    require(first.status && first.id==1 && first.payload==ByteBuffer{std::byte{41}}, "first terminal result was overwritten");
    require(worker.request({}).status.code==ErrorCode::worker_exited, "retired session admitted work");
    require(bool(worker.shutdown()), "session cleanup failed");
}
}
int main(int argc, char** argv) {
    if (argc==2 && std::string(argv[1])=="child") return child();
    try {
        for (int i=0; i<16; ++i) run_case();
        std::cout << "PASS: duplicate-before-collection preserves first terminal result and retires session (16/16)\n";
        return 0;
    } catch (const std::exception& e) { std::cerr << "FAIL: " << e.what() << '\n'; return 1; }
}
