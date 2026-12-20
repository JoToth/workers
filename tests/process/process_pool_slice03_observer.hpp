#pragma once

// Linux test-only observation: inspect the current process's *real* OS children.
// No production API or process-spawn implementation is added during RED.
#include <algorithm>
#include <cerrno>
#include <cctype>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

namespace slice03 {
// Accept a procfs root for deterministic regression fixtures. On Linux the
// /proc/self/task/<tid>/children files are *per thread*, not per process.
// A child launched by the ProcessPoolSupervisor thread can therefore be absent
// from the thread-group leader's children file even though its PPid is ours.
inline std::set<pid_t> child_pids_from_proc(const std::filesystem::path& proc_root,
                                            pid_t parent_pid) {
    std::set<pid_t> result;
    // Never return early from /proc/self/task/<leader>/children: that list
    // only covers the leader's own child tasks. Our supervised child is
    // posix_spawn()ed by a separate std::jthread. A child's status PPid
    // identifies the parent *process* across all of its spawning threads.
    pid_t pid = -1;
    std::error_code error;
    for (const auto& entry : std::filesystem::directory_iterator(proc_root, error)) {
        const auto name = entry.path().filename().string();
        if (name.empty() || !std::all_of(name.begin(), name.end(),
                [](unsigned char ch) { return std::isdigit(ch) != 0; })) continue;
        std::ifstream status(entry.path() / "status");
        std::string line;
        while (std::getline(status, line)) {
            if (line.rfind("PPid:", 0) != 0) continue;
            pid_t parent = -1;
            std::istringstream(line.substr(5)) >> parent;
            if (parent == parent_pid) {
                std::istringstream(name) >> pid;
                if (pid > 0) result.insert(pid);
            }
            break;
        }
    }
    return result;
}
inline std::set<pid_t> child_pids() {
    return child_pids_from_proc("/proc", ::getpid());
}
inline bool is_executable(pid_t pid, const std::filesystem::path& executable) {
    std::error_code error;
    const auto actual = std::filesystem::read_symlink("/proc/" + std::to_string(pid) + "/exe", error);
    if (error) return false;
    return std::filesystem::equivalent(actual, executable, error) && !error;
}
inline std::optional<pid_t> find_live_child(const std::set<pid_t>& before,
                                            const std::filesystem::path& executable) {
    for (pid_t pid : child_pids()) {
        if (!before.contains(pid) && is_executable(pid, executable) && ::kill(pid, 0) == 0)
            return pid;
    }
    return std::nullopt;
}
struct ChildCleanup {
    const std::set<pid_t> before{child_pids()};
    const std::filesystem::path executable;
    explicit ChildCleanup(std::filesystem::path file) : executable(std::move(file)) {}
    ChildCleanup(const ChildCleanup&) = delete;
    ChildCleanup& operator=(const ChildCleanup&) = delete;
    ~ChildCleanup() {
        // Only touch newly-created direct children running our known test executable.
        for (pid_t pid : child_pids()) {
            if (before.contains(pid) || !is_executable(pid, executable)) continue;
            (void)::kill(pid, SIGKILL);
            int status = 0;
            while (::waitpid(pid, &status, 0) == -1 && errno == EINTR) {}
        }
    }
};
} // namespace slice03
