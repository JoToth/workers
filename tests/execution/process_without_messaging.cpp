#include <Workers/process/process_worker.hpp>
#include <Workers/process/process_pool.hpp>
#include <Workers/process/policy_process_worker.hpp>
#include <chrono>
#include <cerrno>
#include <csignal>
#include <filesystem>
#include <fcntl.h>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <system_error>
#include <unistd.h>
using namespace Workers::process;
using namespace std::chrono_literals;
namespace {
void require(bool v, const char* message) { if (!v) throw std::runtime_error(message); }
ProcessSpec spec(const char* mode) {
    ProcessSpec s;
    s.executable = std::filesystem::canonical("/proc/self/exe");
    s.arguments = {mode};
    s.shutdown_timeout = 500ms;
    return s;
}
}
// Reuse the existing Linux/libstdc++ fault seam from the process suite.
#if defined(__GLIBCXX__)
namespace { thread_local bool fail_observer_start = false; }
extern "C" void __real__ZNSt6thread15_M_start_threadESt10unique_ptrINS_6_StateESt14default_deleteIS1_EEPFvvE(void*, void*, void*);
extern "C" void __wrap__ZNSt6thread15_M_start_threadESt10unique_ptrINS_6_StateESt14default_deleteIS1_EEPFvvE(void* self, void* state, void* init) {
    if (fail_observer_start) {
        fail_observer_start = false;
        throw std::system_error(std::make_error_code(std::errc::resource_unavailable_try_again));
    }
    __real__ZNSt6thread15_M_start_threadESt10unique_ptrINS_6_StateESt14default_deleteIS1_EEPFvvE(self, state, init);
}
#endif
int main(int argc, char** argv) {
    if (argc == 2) {
        if (std::string_view(argv[1]) == "exit") {
            errno = 0;
            return ::fcntl(3, F_GETFD) == -1 && errno == EBADF ? 17 : 98;
        }
        if (std::string_view(argv[1]) == "wait") {
            for (;;) ::pause();
        }
    }
    try {
        auto external = spec("exit"); external.executable = "/bin/true"; external.arguments.clear();
        ProcessWorker normal_program(external);
        require(bool(normal_program.start()), "external executable without Workers protocol");
        const auto external_limit = std::chrono::steady_clock::now() + 2s;
        while (!normal_program.exit() && std::chrono::steady_clock::now() < external_limit) std::this_thread::sleep_for(2ms);
        require(normal_program.exit() && normal_program.exit()->exit_code == 0, "external program exit");
        require(bool(normal_program.shutdown()), "external program retired");
        ProcessPolicy policy{}; policy.sandbox.prevent_privilege_gain = true;
        PolicyProcessWorker unsupported(external, {}, policy, "/nonexistent/workers-policy-launcher");
        require(unsupported.start().code == ErrorCode::unsupported_feature, "unsupported policy composition fails closed");
        require(unsupported.state() == State::failed && !unsupported.exit(), "no unprotected child launched");
        ProcessWorker worker(spec("exit"));
        require(bool(worker.start()), "a normal child must start without READY or a channel");
        const auto limit = std::chrono::steady_clock::now() + 2s;
        while (!worker.exit() && std::chrono::steady_clock::now() < limit) std::this_thread::sleep_for(2ms);
        require(worker.exit() && worker.exit()->exit_code == 17, "normal child status or descriptor inheritance");
        require(bool(worker.shutdown()), "shutdown after exit");
        ProcessWorker waiting(spec("wait"));
        require(bool(waiting.start()), "standalone running child");
        require(waiting.request({}).status.code == ErrorCode::unsupported_feature, "execution must not imply messaging");
        require(bool(waiting.shutdown()), "standalone shutdown must not need a messaging reply");
        require(waiting.exit() && waiting.exit()->signal == SIGTERM && waiting.exit()->kind == ExitKind::terminated_by_parent, "standalone shutdown signal");
        auto invalid = spec("exit"); invalid.executable = "/nonexistent/workers-execution-test";
        ProcessWorker missing(invalid);
        require(missing.start().code == ErrorCode::spawn_failed, "invalid executable");
#if defined(__GLIBCXX__)
        ProcessWorker observer_failure(spec("wait"));
        fail_observer_start = true;
        require(observer_failure.start().code == ErrorCode::resource_limit && !fail_observer_start, "observer startup failure");
        require(observer_failure.state() == State::failed && observer_failure.exit().has_value(), "spawned child reaped after observer failure");
        require(bool(observer_failure.shutdown()), "observer failure has no outstanding child ownership");
#endif
        ProcessPool pool({spec("wait"), spec("wait")});
        require(bool(pool.start()), "standalone pool start");
        require(bool(pool.shutdown()), "standalone pool shutdown");
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
