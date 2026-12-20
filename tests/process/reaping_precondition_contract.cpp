#include "../../tests/support/legacy_request_reply_peer.hpp"
#include <Workers/process/cooperative_process_worker.hpp>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <filesystem>
#include <iostream>
#include <spawn.h>
#include <stdexcept>
#include <string_view>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

using namespace Workers::process;
using namespace std::chrono_literals;
namespace {
using Clock = std::chrono::steady_clock;
unsigned spawn_calls = 0;
bool fail_query = false;
void require(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
void passive_handler(int) {}
}
extern "C" int __real_sigaction(int, const struct sigaction*, struct sigaction*);
extern "C" int __real_posix_spawn(pid_t*, const char*, const posix_spawn_file_actions_t*, const posix_spawnattr_t*, char* const[], char* const[]);
extern "C" int __wrap_sigaction(int signal, const struct sigaction* action, struct sigaction* old) {
    if (fail_query && signal == SIGCHLD && !action && old) { errno = EIO; return -1; }
    return __real_sigaction(signal, action, old);
}
extern "C" int __wrap_posix_spawn(pid_t* pid, const char* path, const posix_spawn_file_actions_t* actions, const posix_spawnattr_t* attr, char* const argv[], char* const envp[]) {
    ++spawn_calls;
    return __real_posix_spawn(pid, path, actions, attr, argv, envp);
}
namespace {
struct Disposition {
    struct sigaction saved{};
    Disposition(void (*handler)(int), int flags = 0) {
        struct sigaction action{};
        action.sa_handler = handler;
        action.sa_flags = flags;
        sigemptyset(&action.sa_mask);
        require(__real_sigaction(SIGCHLD, &action, &saved) == 0, "cannot set test disposition");
    }
    ~Disposition() { fail_query = false; (void)__real_sigaction(SIGCHLD, &saved, nullptr); }
    void verify(void (*handler)(int), int flags) const {
        struct sigaction current{};
        require(__real_sigaction(SIGCHLD, nullptr, &current) == 0, "cannot inspect disposition");
        require(current.sa_handler == handler && (current.sa_flags & SA_NOCLDWAIT) == flags, "library changed parent disposition");
    }
};
ProcessSpec spec(bool cooperative = false) {
    ProcessSpec s; s.legacy_request_reply = true;
    s.executable = std::filesystem::canonical("/proc/self/exe");
    s.arguments = {"child", cooperative ? "cooperative" : "basic"};
    s.max_frame_size = 8;
    s.startup_timeout = 500ms;
    s.shutdown_timeout = 500ms;
    return s;
}
int child(bool cooperative) {
    LegacyRequestReplyPeer ch({8, 1});
    if (!ch.start(cooperative ? ChildMode::cooperative_cancellation : ChildMode::basic, Clock::now() + 2s)) return 2;
    const auto event = ch.receive(Clock::now() + 2s);
    return event.status && event.kind == ChildEventKind::shutdown ? 0 : 3;
}
template<class Worker>
void rejected(Worker& worker, ErrorCode expected) {
    const auto before = spawn_calls;
    const auto result = worker.start();
    // In the baseline, a child can actually start. Close it before reporting RED.
    if (result) (void)worker.shutdown();
    require(spawn_calls == before, "incompatible ownership configuration reached spawn");
    require(result.code == expected, "wrong startup failure category");
    require(worker.state() == State::failed && !worker.exit(), "refusal invented an exit or wrong state");
    require(bool(worker.shutdown()), "refused startup left cleanup work");
}
void ignored() {
    Disposition d(SIG_IGN);
    ProcessWorker worker(spec());
    rejected(worker, ErrorCode::invalid_configuration);
    d.verify(SIG_IGN, 0);
}
void no_cld_wait() {
    Disposition d(SIG_DFL, SA_NOCLDWAIT);
    ConfiguredProcessWorker configured(spec(), IpcLimits{});
    rejected(configured, ErrorCode::invalid_configuration);
    CooperativeProcessWorker cooperative(spec(true), IpcLimits{});
    rejected(cooperative, ErrorCode::invalid_configuration);
    d.verify(SIG_DFL, SA_NOCLDWAIT);
}
void query_error() {
    Disposition d(SIG_DFL);
    ProcessWorker worker(spec());
    fail_query = true;
    rejected(worker, ErrorCode::spawn_failed);
    fail_query = false;
    d.verify(SIG_DFL, 0);
}
void allowed(void (*handler)(int)) {
    Disposition d(handler);
    const auto before = spawn_calls;
    ProcessWorker worker(spec());
    require(bool(worker.start()), "compatible disposition rejected");
    require(spawn_calls == before + 1, "normal child did not spawn");
    require(bool(worker.shutdown()), "normal child did not shut down");
    const auto exit = worker.exit();
    require(exit && exit->kind == ExitKind::exited && exit->exit_code == 0, "actual exit status lost");
    d.verify(handler, 0);
}
void independent_children() {
    Disposition d(SIG_DFL);
    // This application-owned child is not a Workers child. Leave its actual
    // terminal status waitable throughout two independent worker lifetimes.
    std::string executable = std::filesystem::canonical("/proc/self/exe").string();
    char mode[] = "application-child";
    char* argv[] = {executable.data(), mode, nullptr};
    struct ApplicationChild {
        pid_t pid{-1};
        ~ApplicationChild() {
            if (pid > 0) {
                int status{};
                while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
            }
        }
    } application;
    require(__real_posix_spawn(&application.pid, executable.c_str(), nullptr, nullptr, argv, environ) == 0,
            "application child failed to start");
    siginfo_t info{};
    int observed;
    do { observed = ::waitid(P_PID, static_cast<id_t>(application.pid), &info, WEXITED | WNOWAIT); }
    while (observed < 0 && errno == EINTR);
    require(observed == 0 && info.si_pid == application.pid && info.si_code == CLD_EXITED && info.si_status == 23,
            "application child not waitable");
    ProcessWorker first(spec());
    ProcessWorker second(spec());
    require(bool(first.start()) && bool(second.start()), "independent worker startup failed");
    require(bool(first.shutdown()), "first worker shutdown failed");
    require(first.exit() && first.exit()->exit_code == 0, "first worker exit lost");
    require(second.state() == State::running && !second.exit(), "first cleanup affected second worker");
    require(bool(second.shutdown()), "second worker shutdown failed");
    require(second.exit() && second.exit()->exit_code == 0, "second worker exit lost");
    int status{};
    pid_t collected;
    do { collected = ::waitpid(application.pid, &status, 0); } while (collected < 0 && errno == EINTR);
    require(collected == application.pid, "Workers consumed an application-owned child status");
    application.pid = -1;
    require(WIFEXITED(status) && WEXITSTATUS(status) == 23, "application child status changed");
    d.verify(SIG_DFL, 0);
}
}
int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "application-child") return 23;
    if (argc == 3 && std::string_view(argv[1]) == "child") return child(std::string_view(argv[2]) == "cooperative");
    try {
        if (argc != 1) return 2;
        ignored(); std::cout << "PASS: explicit SIGCHLD ignore refuses spawn\n";
        no_cld_wait(); std::cout << "PASS: SA_NOCLDWAIT refuses configured and cooperative spawn\n";
        query_error(); std::cout << "PASS: disposition query failure refuses spawn\n";
        allowed(SIG_DFL); std::cout << "PASS: default SIGCHLD disposition preserves normal lifecycle\n";
        allowed(passive_handler); std::cout << "PASS: passive SIGCHLD handler is preserved\n";
        independent_children(); std::cout << "PASS: independent Workers and application child ownership\n";
        return 0;
    } catch (const std::exception& e) { std::cerr << "FAIL: " << e.what() << '\n'; return 5; }
}
