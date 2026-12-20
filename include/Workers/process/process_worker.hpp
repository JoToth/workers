#pragma once

#include <chrono>
#include <Workers/timeout.hpp>
#include <condition_variable>
#include <map>
#include <memory>
#include <thread>
#include <stop_token>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace Workers::runtime { class ProcessMessageAdmission; }
namespace Workers::execution::detail { class ProcessLease; }

namespace Workers::process {
namespace detail { class BodyCgroup; }

using ByteBuffer = std::vector<std::byte>;

enum class ErrorCode {
    none, invalid_configuration, spawn_failed, startup_timeout,
    handshake_failed, protocol_error, transport_error, resource_limit,
    request_timeout, worker_exited, shutdown_timeout, termination_failed,
    unsupported_feature, request_cancelled, reap_timeout, policy_verification_failed
};

enum class State { created, starting, running, stopping, exited, crashed, killed, failed };

enum class ExitKind { exited, signaled, terminated_by_parent };

// Retirement reason, separate from the actual kernel wait status.
// none: no cause established; unknown: ownership lost without a known cause.
enum class RestartCause { none, clean_exit, crash, protocol_violation, startup_failure,
                          parent_requested_termination, transport_failure, unknown };

struct ProcessExit {
    ExitKind kind{ExitKind::exited};
    std::optional<int> exit_code;
    std::optional<int> signal;
};

// Each standard stream is configured independently. The legacy request/reply adapter uses fd 3.
enum class StdioPolicy { inherit, null_device };

struct ProcessSpec {
    std::filesystem::path executable;
    std::vector<std::string> arguments;
    std::chrono::milliseconds startup_timeout{ProcessTimeoutOptions::default_startup};
    std::chrono::milliseconds shutdown_timeout{ProcessTimeoutOptions::default_shutdown};
    std::chrono::milliseconds request_timeout{ProcessTimeoutOptions::default_request};
    std::size_t max_frame_size{1024 * 1024};
    // If nonempty, replaces the child's inherited environment (KEY=VALUE entries).
    std::vector<std::string> environment;
    std::optional<std::filesystem::path> working_directory;
    StdioPolicy stdin_policy{StdioPolicy::inherit};
    StdioPolicy stdout_policy{StdioPolicy::inherit};
    StdioPolicy stderr_policy{StdioPolicy::inherit};
    // Structured overrides. Unset fields inherit the legacy defaults above.
    // Off disables a time budget; termination off skips optional TERM grace.
    TimeoutOptions timeout;
    // Transitional compatibility only: explicitly select the old framed request/reply
    // path. Ordinary process execution does not open an application channel.
    bool legacy_request_reply{false};
};

struct Status {
    ErrorCode code{ErrorCode::none};
    std::string diagnostic;
    [[nodiscard]] explicit operator bool() const noexcept { return code == ErrorCode::none; }
};

struct Response {
    Status status;
    std::uint64_t id{};
    ByteBuffer payload;
};

// Concurrent callers share one framed channel; response IDs are independently routed.
class ProcessWorker final {
public:
    explicit ProcessWorker(ProcessSpec spec);
    ProcessWorker(const ProcessWorker&) = delete;
    ProcessWorker& operator=(const ProcessWorker&) = delete;
    ProcessWorker(ProcessWorker&&) = delete;
    ProcessWorker& operator=(ProcessWorker&&) = delete;
    ~ProcessWorker() noexcept;

    [[nodiscard]] Status start();
    [[nodiscard]] Response request(std::span<const std::byte> payload);
    // Drains an admitted direct-delivery callback before stopping the child.
    // Same-session shutdown from that callback is rejected without mutation.
    [[nodiscard]] Status shutdown();
    // After graceful timeout, optionally allow TERM before mandatory hard cleanup.
    // Zero retains the legacy behavior; valid grace is 0..1 hour.
    [[nodiscard]] Status shutdown_with_escalation(std::chrono::milliseconds termination_grace);
    // Explicit separate reap budget; timeout retains ownership for retry.
    [[nodiscard]] Status shutdown_with_deadlines(std::chrono::milliseconds termination_grace, std::chrono::milliseconds reap_timeout);
    [[nodiscard]] State state() const noexcept;
    [[nodiscard]] std::optional<ProcessExit> exit() const noexcept;
    // The established cause is independent of exit() and may precede reaping.
    [[nodiscard]] RestartCause restart_cause() const noexcept;

private:
    friend class Workers::runtime::ProcessMessageAdmission;
    friend class Workers::execution::detail::ProcessLease;
    [[nodiscard]] Status start_body(const std::function<void()>& body, detail::BodyCgroup* cgroup = nullptr);
    [[nodiscard]] Status start_executable(detail::BodyCgroup& gate);
    friend class ProcessPool; // Pool retains unresolved child ownership for cleanup retry.
    friend class ConfiguredProcessWorker;
    friend class CooperativeProcessWorker;
    friend class PolicyProcessWorker;
    [[nodiscard]] Status start_with_policy_limits(std::size_t handshake_limit, std::size_t capacity, bool require_cooperative,
        const struct ProcessPolicy* policy, const std::filesystem::path* launcher);
    [[nodiscard]] Status start_with_limits(std::size_t handshake_limit, std::size_t capacity);
    [[nodiscard]] Status start_with_limits(std::size_t handshake_limit, std::size_t capacity, bool require_cooperative);
    [[nodiscard]] Response request_with_capacity(std::span<const std::byte> payload, std::size_t capacity);
    [[nodiscard]] Response request_with_cancel(std::span<const std::byte> payload, std::size_t capacity, std::stop_token token);
    [[nodiscard]] Response request_with_policy(std::span<const std::byte> payload, std::size_t capacity, std::stop_token token, bool keep_worker_on_timeout);
    [[nodiscard]] Response request_with_policy(std::span<const std::byte> payload, std::size_t capacity, std::stop_token token, bool keep_worker_on_timeout, bool cooperative);
    struct Pending {
        std::condition_variable cv;
        bool done{false};
        bool awaiting_late_response{false};
        bool cooperative_cancelled{false};
        bool cooperative_reply_seen{false};
        Response response;
    };
    void send_cooperative_cancel(std::uint64_t id, const Pending& pending);
    void receive_loop() noexcept;
    void fail_pending_locked(Status status) noexcept;
    void join_receiver() noexcept;
    [[nodiscard]] Status stop_locked(bool graceful) noexcept;
    [[nodiscard]] Status stop_locked_until(bool graceful, std::chrono::steady_clock::time_point deadline) noexcept;
    [[nodiscard]] Status stop_locked_until(bool graceful, std::chrono::steady_clock::time_point deadline, std::chrono::milliseconds termination_grace) noexcept;
    [[nodiscard]] Status shutdown_impl(std::chrono::milliseconds termination_grace, std::optional<std::chrono::milliseconds> reap_timeout);
    [[nodiscard]] Status stop_locked_until(bool graceful, std::chrono::steady_clock::time_point deadline, std::chrono::milliseconds termination_grace, std::optional<std::chrono::milliseconds> reap_timeout) noexcept;
    // Private packed state: keep the original State-sized storage and all ABI
    // offsets. Only state_locked() exposes the low byte to existing callers.
    [[nodiscard]] State state_locked() const noexcept;
    void set_state_locked(State state) const noexcept;
    [[nodiscard]] RestartCause cause_locked() const noexcept;
    void set_cause_locked(RestartCause cause) const noexcept;
    [[nodiscard]] Status stop_locked(bool graceful, RestartCause cause) noexcept;
    [[nodiscard]] Status stop_locked_until(bool graceful, std::chrono::steady_clock::time_point deadline,
        std::chrono::milliseconds termination_grace, std::optional<std::chrono::milliseconds> reap_timeout,
        RestartCause cause) noexcept;
    void observe_exit_locked() const noexcept;
    bool try_observe_exit_locked() const noexcept;
    Status observation_failure_locked() noexcept;
    void close_channel_locked() const noexcept;
    ProcessSpec spec_;
    // Tree dispatch gate -> delivery gate -> process state mutex. Never hold
    // the delivery gate while doing initial IPC or waiting for the tree gate.
    std::recursive_mutex delivery_mutex_;
    std::size_t delivery_depth_{0};
    mutable std::mutex mutex_;
    std::mutex write_mutex_;
    std::thread receiver_;
    std::map<std::uint64_t, std::shared_ptr<Pending>> pending_;
    mutable State state_{State::created};
    mutable int fd_{-1};
    // Keep a shut-down socket open until the receiver and concurrent writers stop.
    mutable int retired_fd_{-1};
    mutable int pid_{-1};
    std::uint64_t next_id_{1};
    mutable std::optional<ProcessExit> exit_;
};

} // namespace Workers::process
