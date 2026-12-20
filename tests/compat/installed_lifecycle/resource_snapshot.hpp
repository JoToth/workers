#pragma once
// Linux per-test-process resource accounting. No process-global kernel changes.
#include <cerrno>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <sys/wait.h>
#include <unistd.h>

namespace lifecycle {
using namespace std::chrono_literals;
inline void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}
inline std::size_t directory_size(const char* path) {
    std::size_t count=0;
    for (const auto& entry:std::filesystem::directory_iterator(path)) {
        (void)entry; ++count;
    }
    return count;
}
struct Resources {
    std::size_t fds, threads;
    bool operator==(const Resources&) const = default;
};
inline Resources resources() { return {directory_size("/proc/self/fd"),directory_size("/proc/self/task")}; }
inline void restored(Resources before) {
    // A just-joined kernel task may remain visible in /proc briefly.
    const auto deadline=std::chrono::steady_clock::now()+3s;
    for (;;) {
        const auto actual=resources();
        if (actual==before) return;
        if (std::chrono::steady_clock::now()>=deadline)
            throw std::runtime_error("resources not restored: fds "+std::to_string(actual.fds)+" vs "+std::to_string(before.fds)+
                ", tasks "+std::to_string(actual.threads)+" vs "+std::to_string(before.threads));
        std::this_thread::sleep_for(10ms);
    }
}
inline void no_children() {
    // WNOWAIT never collects status. ECHILD proves no live or zombie child
    // remains, even on kernels without /proc/<pid>/task/<tid>/children.
    siginfo_t info{}; errno=0;
    require(waitid(P_ALL,0,&info,WEXITED|WNOHANG|WNOWAIT)==-1 && errno==ECHILD,
            "live or zombie child remains");
}
inline void reaped(const std::set<pid_t>& owned) {
    no_children();
    for (pid_t pid:owned) {
        siginfo_t info{}; errno=0;
        require(waitid(P_PID,static_cast<id_t>(pid),&info,WEXITED|WNOHANG|WNOWAIT)==-1 && errno==ECHILD,
                "previously owned child still waitable");
    }
}
}
