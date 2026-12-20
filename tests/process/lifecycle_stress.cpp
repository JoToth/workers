// Linux-only, stand-alone ProcessWorker lifecycle stress runner.
// Deliberately not part of the coverage CTest suite: the normal 100% gate
// remains independently reproducible and this can be repeated as a soak test.
#include <Workers/process/process_worker.hpp>
#include <Workers/process/process_pool.hpp>
#include "process_pool_slice03_observer.hpp"
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <dirent.h>
#include <future>
#include <latch>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
#include <cerrno>
#include <csignal>
#include <sys/wait.h>

using namespace Workers::process;
using namespace std::chrono_literals;
namespace {

[[noreturn]] void fail(const std::string& scenario, int iteration, const std::string& why) {
    throw std::runtime_error(scenario + " iteration=" + std::to_string(iteration) + ": " + why);
}
void check(bool condition, const std::string& scenario, int iteration, const char* why) {
    if (!condition) fail(scenario, iteration, why);
}
ProcessSpec spec(const std::string& mode, std::chrono::milliseconds timeout = 1500ms) {
    ProcessSpec s; s.legacy_request_reply = true;
    s.executable = ECHO_CHILD_PATH;
    s.arguments = {mode};
    s.startup_timeout = 1500ms;
    s.request_timeout = timeout;
    s.shutdown_timeout = 200ms;
    return s;
}
ByteBuffer payload(unsigned seed) {
    return {std::byte(seed & 0xffu), std::byte((seed >> 8) & 0xffu), std::byte{0}, std::byte{0xff}};
}
std::size_t fd_count() {
    DIR* dir = ::opendir("/proc/self/fd");
    if (!dir) throw std::runtime_error("unable to read /proc/self/fd");
    std::size_t count = 0;
    while (const auto* ent = ::readdir(dir)) {
        if (ent->d_name[0] != '.') ++count;
    }
    ::closedir(dir);
    return count;
}
void no_zombies(const std::string& scenario, int iteration) {
    int status = 0;
    errno = 0;
    const pid_t pid = ::waitpid(-1, &status, WNOHANG);
    // A dedicated runner owns no other children. A positive result means an
    // unreaped worker, and the waitpid call itself has now cleaned it up.
    check(pid == -1 && errno == ECHILD, scenario, iteration,
          "unreaped child process (or unexpected live child)");
}
void repeated_lifecycle(int iterations) {
    const std::string name = "start-request-shutdown";
    for (int i = 0; i < iterations; ++i) {
        {
            ProcessWorker worker(spec("echo"));
            check(static_cast<bool>(worker.start()), name, i, "start failed");
            auto bytes = payload(static_cast<unsigned>(i));
            const auto reply = worker.request(bytes);
            check(static_cast<bool>(reply.status) && reply.payload == bytes && reply.id == 1,
                  name, i, "incorrect echo or correlation id");
            check(static_cast<bool>(worker.shutdown()), name, i, "shutdown failed");
            check(worker.exit().has_value(), name, i, "exit not observed");
        }
        no_zombies(name, i);
    }
}
void reversed_replies(int iterations) {
    const std::string name = "reverse-correlated-requests";
    for (int i = 0; i < iterations; ++i) {
        ProcessWorker worker(spec("two-in-flight-reversed", 2200ms));
        check(static_cast<bool>(worker.start()), name, i, "start failed");
        std::latch gate(3);
        auto ask = [&](ByteBuffer bytes) {
            return std::async(std::launch::async, [&, bytes=std::move(bytes)] {
                gate.count_down(); gate.wait();
                return worker.request(bytes);
            });
        };
        const auto left = payload(static_cast<unsigned>(i * 2));
        const auto right = payload(static_cast<unsigned>(i * 2 + 1));
        auto a = ask(left);
        auto b = ask(right);
        gate.count_down(); gate.wait();
        const auto ra = a.get();
        const auto rb = b.get();
        check(static_cast<bool>(ra.status) && static_cast<bool>(rb.status), name, i, "request failed");
        check(ra.id != rb.id && ra.payload == left && rb.payload == right,
              name, i, "wrong request/response correlation");
        check(static_cast<bool>(worker.shutdown()), name, i, "shutdown failed");
        no_zombies(name, i);
    }
}
void shutdown_while_pending(int iterations) {
    const std::string name = "shutdown-with-pending-request";
    for (int i = 0; i < iterations; ++i) {
        ProcessWorker worker(spec("hang", 1800ms));
        check(static_cast<bool>(worker.start()), name, i, "start failed");
        auto result = std::async(std::launch::async, [&] { return worker.request(payload(i)); });
        // Allow the asynchronous request to enter the child before stop.
        std::this_thread::sleep_for(15ms);
        (void)worker.shutdown(); // Hanging child may require forced termination.
        check(result.wait_for(3s) == std::future_status::ready, name, i, "pending request did not unblock");
        check(!static_cast<bool>(result.get().status), name, i, "pending request unexpectedly succeeded");
        check(worker.exit().has_value(), name, i, "child not reaped");
        no_zombies(name, i);
    }
}
void timeout_with_concurrent_requests(int iterations) {
    const std::string name = "concurrent-request-timeout";
    for (int i = 0; i < iterations; ++i) {
        ProcessWorker worker(spec("hang", 140ms));
        check(static_cast<bool>(worker.start()), name, i, "start failed");
        std::latch gate(3);
        auto ask = [&](unsigned seed) {
            return std::async(std::launch::async, [&, seed] {
                gate.count_down(); gate.wait();
                return worker.request(payload(seed));
            });
        };
        auto a = ask(static_cast<unsigned>(i));
        auto b = ask(static_cast<unsigned>(i+1000));
        gate.count_down(); gate.wait();
        check(a.wait_for(3s) == std::future_status::ready &&
              b.wait_for(3s) == std::future_status::ready, name, i,
              "waiting requests did not finish after timeout");
        check(!static_cast<bool>(a.get().status) && !static_cast<bool>(b.get().status),
              name, i, "timed out request unexpectedly succeeded");
        check(worker.exit().has_value(), name, i, "child not reaped");
        no_zombies(name, i);
    }
}
void child_exit_under_requests(int iterations) {
    const std::string name = "child-exit-with-concurrent-callers";
    for (int i = 0; i < iterations; ++i) {
        ProcessWorker worker(spec("exit-after-ready", 500ms));
        const auto started = worker.start();
        // Child can exit immediately after READY; start may legitimately race
        // with exit observation, but no caller may hang or report success.
        if (started) {
            auto a = std::async(std::launch::async, [&] { return worker.request(payload(i)); });
            auto b = std::async(std::launch::async, [&] { return worker.request(payload(i+1000)); });
            check(a.wait_for(3s) == std::future_status::ready &&
                  b.wait_for(3s) == std::future_status::ready, name, i, "caller blocked after child exit");
            check(!static_cast<bool>(a.get().status) && !static_cast<bool>(b.get().status),
                  name, i, "exited child delivered a successful reply");
        }
        (void)worker.shutdown();
        check(worker.exit().has_value(), name, i, "missing child exit observation");
        no_zombies(name, i);
    }
}
// Slice 13: repeat *genuinely overlapping* pool shutdown/supervision calls
// after an externally killed child, then verify no replacement survives.
// This complements the ordinary Catch2 ordering assertion and is a standalone
// stress/TSAN target, never a coverage exclusion.
void concurrent_pool_shutdown_supervision(int iterations) {
    const std::string name = "concurrent-pool-shutdown-supervision";
    for (int i = 0; i < iterations; ++i) {
        ProcessSpec child_spec = spec("echo");
        slice03::ChildCleanup cleanup(child_spec.executable);
        ProcessPool pool(std::vector<ProcessSpec>{child_spec});
        check(static_cast<bool>(pool.start()), name, i, "pool start failed");
        const auto token = pool.slot_handle(0);
        check(token.has_value(), name, i, "missing child handle");
        const auto child = slice03::find_live_child(cleanup.before, child_spec.executable);
        check(child.has_value(), name, i, "missing direct child");
        check(::kill(*child, SIGKILL) == 0, name, i, "kill child failed");
        const auto deadline = std::chrono::steady_clock::now() + 2s;
        while (!pool.unexpected_exit(*token).has_value() &&
               std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(1ms);
        }
        check(pool.unexpected_exit(*token).has_value(), name, i, "child exit not observed");

        std::latch gate(3);
        Status stopped, supervised;
        std::thread a([&] {
            gate.count_down(); gate.wait();
            supervised = pool.supervise_once();
        });
        std::thread b([&] {
            gate.count_down(); gate.wait();
            stopped = pool.shutdown();
        });
        gate.count_down(); gate.wait();
        a.join(); b.join();
        check(stopped.code == ErrorCode::none, name, i, "shutdown failed");
        check(supervised.code == ErrorCode::none ||
              supervised.code == ErrorCode::invalid_configuration,
              name, i, "supervision returned invalid error");
        check(!pool.slot_handle(0).has_value(), name, i, "owned slot resurrected");
        check(!pool.is_current(*token), name, i, "stale child handle accepted");
        check(!slice03::find_live_child(cleanup.before, child_spec.executable).has_value(),
              name, i, "leftover child after shutdown");
        no_zombies(name, i);
    }
}

void multithreaded_parent_spawn(int iterations) {
    const std::string name = "multithreaded-parent-spawn";
    std::atomic<bool> running{true};
    std::thread background([&] {
        while (running.load(std::memory_order_relaxed)) std::this_thread::yield();
    });
    try { repeated_lifecycle(iterations); }
    catch (...) { running = false; background.join(); throw; }
    running = false;
    background.join();
    no_zombies(name, iterations);
}
} // namespace

int main(int argc, char** argv) {
    if (argc > 2) { std::fprintf(stderr, "usage: %s [iterations: 1..100]\n", argv[0]); return 2; }
    int iterations = 5;
    if (argc == 2) {
        char* end = nullptr;
        const long n = std::strtol(argv[1], &end, 10);
        if (*argv[1] == '\0' || *end != '\0' || n < 1 || n > 100) {
            std::fprintf(stderr, "iterations must be an integer in [1,100]\n"); return 2;
        }
        iterations = static_cast<int>(n);
    }
    try {
        const auto baseline = fd_count();
        no_zombies("baseline", 0);
        repeated_lifecycle(iterations);
        reversed_replies(iterations);
        shutdown_while_pending(iterations);
        timeout_with_concurrent_requests(iterations);
        child_exit_under_requests(iterations);
        multithreaded_parent_spawn(iterations);
        concurrent_pool_shutdown_supervision(iterations);
        const auto after = fd_count();
        check(after == baseline, "fd-leak", iterations, "open file descriptor count changed");
        no_zombies("final", iterations);
        std::printf("Process lifecycle stress PASS: %d iterations x 7 scenarios; fds %zu -> %zu; no zombies\n",
                    iterations, baseline, after);
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "Process lifecycle stress FAIL: %s\n", e.what());
        return 1;
    }
}
