#include "../../tests/support/legacy_request_reply_peer.hpp"
#include <Workers/process/cooperative_process_worker.hpp>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <pthread.h>
#include <stdexcept>
#include <string_view>
#include <thread>

using namespace Workers::process;
using namespace std::chrono_literals;
namespace {
using Clock = std::chrono::steady_clock;
enum class Role { none, start, shutdown };
thread_local Role role = Role::none;
thread_local unsigned unlocks = 0;
std::atomic<pthread_mutex_t*> start_gate{nullptr}, shutdown_gate{nullptr};
std::atomic<bool> before_join{false}, resume_shutdown{false}, gate_timed_out{false};
void require(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
template<class Predicate> bool await(Predicate predicate, std::chrono::milliseconds timeout) {
    const auto deadline = Clock::now() + timeout;
    while (!predicate() && Clock::now() < deadline) std::this_thread::sleep_for(1ms);
    return predicate();
}
}
extern "C" int __real_pthread_mutex_lock(pthread_mutex_t*);
extern "C" int __real_pthread_mutex_unlock(pthread_mutex_t*);
extern "C" int __wrap_pthread_mutex_lock(pthread_mutex_t* mutex) {
    if (role == Role::start && !start_gate.load()) start_gate.store(mutex);
    if (role == Role::shutdown && !shutdown_gate.load()) shutdown_gate.store(mutex);
    return __real_pthread_mutex_lock(mutex);
}
extern "C" int __wrap_pthread_mutex_unlock(pthread_mutex_t* mutex) {
    const int result = __real_pthread_mutex_unlock(mutex);
    // Created-state shutdown releases the initial state lock, then the state
    // and writer locks, before join_receiver(). The delivery gate is still held.
    // Pause after the real third unlock so start can contend at that boundary.
    if (role == Role::shutdown && ++unlocks == 3 && result == 0) {
        before_join.store(true);
        if (!await([] { return resume_shutdown.load(); }, 5s)) gate_timed_out.store(true);
    }
    return result;
}
namespace {
ProcessSpec spec(bool cooperative = false) {
    ProcessSpec s; s.legacy_request_reply = true;
    s.executable = std::filesystem::canonical("/proc/self/exe");
    s.arguments = {"child", cooperative ? "cooperative" : "basic"};
    s.max_frame_size = 8;
    s.startup_timeout = 1500ms;
    s.request_timeout = 1000ms;
    s.shutdown_timeout = 1000ms;
    return s;
}
int child(bool cooperative) {
    LegacyRequestReplyPeer ch({8, 2});
    if (!ch.start(cooperative ? ChildMode::cooperative_cancellation : ChildMode::basic, Clock::now() + 2s)) return 2;
    const auto deadline = Clock::now() + 3s; // RED must also terminate without leaking a child.
    for (;;) {
        const auto event = ch.receive(deadline);
        if (!event.status) return 3;
        if (event.kind == ChildEventKind::shutdown) return 0;
        if (event.kind != ChildEventKind::request || !ch.reply(event.id, event.payload, deadline)) return 4;
    }
}
template<class Worker> void serialized_start(Worker& worker) {
    start_gate.store(nullptr); shutdown_gate.store(nullptr);
    before_join.store(false); resume_shutdown.store(false); gate_timed_out.store(false);
    Status started, stopped;
    std::atomic<bool> start_done{false};
    std::thread stopper([&] { role = Role::shutdown; unlocks = 0; stopped = worker.shutdown(); role = Role::none; });
    const bool paused = await([] { return before_join.load(); }, 2s);
    std::thread starter([&] { role = Role::start; started = worker.start(); role = Role::none; start_done.store(true); });
    const bool attempted = await([] { return start_gate.load() != nullptr; }, 2s);
    const bool same_gate = attempted && start_gate.load() == shutdown_gate.load();
    // Baseline enters the state mutex instead of the delivery gate. Let its
    // start finish before resuming shutdown, forcing the problematic join.
    if (!same_gate) (void)await([&] { return start_done.load(); }, 2s);
    const bool premature_start = start_done.load();
    resume_shutdown.store(true);
    stopper.join(); starter.join();
    require(paused && attempted && !gate_timed_out.load(), "test synchronization failed");
    require(same_gate && !premature_start, "start bypassed lifecycle gate before shutdown receiver join");
    require(bool(stopped) && bool(started), "serialized lifecycle failed");
    require(worker.state() == State::running && !worker.exit(), "pre-start shutdown retired the later child");
    const std::byte message[]{std::byte{42}};
    const auto reply = worker.request(message);
    require(bool(reply.status) && reply.payload == ByteBuffer{std::byte{42}}, "later child cannot process a request");
    require(bool(worker.shutdown()), "later child shutdown failed");
    const auto exit = worker.exit();
    require(exit && exit->kind == ExitKind::exited && exit->exit_code == 0, "later child not reaped normally");
}
}
int main(int argc, char** argv) {
    if (argc == 3 && std::string_view(argv[1]) == "child") return child(std::string_view(argv[2]) == "cooperative");
    try {
        if (argc != 1) return 2;
        { ProcessWorker worker(spec()); serialized_start(worker); }
        std::cout << "PASS: basic worker serializes start with pre-start shutdown\n";
        { ConfiguredProcessWorker worker(spec(), IpcLimits{}); serialized_start(worker); }
        std::cout << "PASS: configured worker serializes start with pre-start shutdown\n";
        { CooperativeProcessWorker worker(spec(true), IpcLimits{}); serialized_start(worker); }
        std::cout << "PASS: cooperative worker serializes start with pre-start shutdown\n";
        return 0;
    } catch (const std::exception& e) { std::cerr << "FAIL: " << e.what() << '\n'; return 5; }
}
