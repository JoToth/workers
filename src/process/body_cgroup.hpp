#pragma once

#include <Workers/cgroup.hpp>
#include "body_start_gate.hpp"
#include "../worker/native_affinity.hpp"
#include <Workers/process/process_worker.hpp>
#include <sys/stat.h>
#include <vector>
#include <memory>
#include <array>
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>

namespace Workers::process::detail {
// An externally managed resource domain. No controller writes, mkdir, rmdir,
// unrelated PID migration or application IPC. The parent pins the directory,
// verifies limits and membership, then releases all children together.
class BodyCgroup final {
    struct Fd {
        int value{-1};
        ~Fd() { reset(); }
        void reset(int next = -1) noexcept { if (value >= 0) ::close(value); value = next; }
        Fd() = default;
        Fd(const Fd&) = delete;
        Fd& operator=(const Fd&) = delete;
    };
    using Options = execution::CgroupOptions;
public:
    [[nodiscard]] Status pin(const Options& options, std::size_t count);
    [[nodiscard]] Status prepare_affinity(std::size_t count);
    void configure_affinity(const std::vector<std::size_t>& requested, bool strict) {
        requested_ = requested; strict_ = strict; observe_affinity_ = true; members_.resize(count_);
    }
    Workers::detail::AffinityMembers take_affinity() noexcept { return std::move(members_); }
    [[nodiscard]] Status prepare(const Options& options, std::size_t count, const struct statx* expected = nullptr);
    [[nodiscard]] int duplicate_directory() const noexcept { return ::fcntl(directory_.value, F_DUPFD_CLOEXEC, 3); }
    [[nodiscard]] std::optional<std::vector<std::size_t>> effective_cpus() const;
    [[nodiscard]] const struct statx& identity() const noexcept { return identity_; }
    [[nodiscard]] Status pin_ancestor(const Options& options, std::size_t count, const struct statx& expected);
    [[nodiscard]] Status attach(pid_t pid);
    [[nodiscard]] Status attach_current_thread(pid_t& tid);
    [[nodiscard]] Status verify_threads(const std::vector<pid_t>& tids) const;
    [[nodiscard]] Status release();
    [[nodiscard]] bool await_release() noexcept;
    [[nodiscard]] bool await_exec_release() noexcept { return gate_.await_release(); }
    void cancel() noexcept;
private:
    static Status denied(const char* reason);
    int control(const char* name, int mode) const noexcept;
    bool matches(const char* name, const std::string& expected) const;
    bool limits_match() const;
    bool task_count_within_limit() const;
    bool member(pid_t pid) const;
    bool thread_member(pid_t tid) const;
    bool write_member(const char* control_name, pid_t id) const;
    Options options_;
    struct statx identity_{};
    std::vector<pid_t> pids_;
    std::size_t count_{};
    Fd directory_;
    BodyStartGate gate_;
    bool observe_affinity_{}, strict_{};
    std::vector<std::size_t> requested_;
    Workers::detail::AffinityMembers members_;
    std::vector<std::unique_ptr<BodyCgroup>> ancestors_;
};
} // namespace Workers::process::detail
