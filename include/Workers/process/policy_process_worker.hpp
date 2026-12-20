#pragma once
#include <Workers/process/configured_process_worker.hpp>
namespace Workers::process {
// Linux launch-time upper bounds, not aggregate descendant or RSS quotas.
struct ResourcePolicy {
    std::optional<std::uint64_t> address_space_bytes;
    std::optional<std::uint64_t> cpu_seconds;
    std::optional<std::uint64_t> open_files;
    std::optional<std::uint64_t> core_bytes;
    std::optional<std::uint64_t> process_count;
};
// Requested properties are mandatory. The initial backend supports preventing
// new privileges, NOT dropping existing ones. Other true properties fail closed.
struct SandboxPolicy {
    bool prevent_privilege_gain{false};
    bool network_denied{false};
    bool filesystem_restricted{false};
    bool privileges_dropped{false};
    bool syscalls_restricted{false};
    bool namespaces_isolated{false};
};
struct ProcessPolicy { ResourcePolicy resources; SandboxPolicy sandbox; };
// Trusted installed launcher and target paths must be absolute. No new authority
// is acquired. The existing ProcessWorker owns the launcher and exec'd target.
class PolicyProcessWorker final {
public:
    PolicyProcessWorker(ProcessSpec spec, IpcLimits limits, ProcessPolicy policy, std::filesystem::path trusted_launcher);
    PolicyProcessWorker(const PolicyProcessWorker&) = delete;
    PolicyProcessWorker& operator=(const PolicyProcessWorker&) = delete;
    PolicyProcessWorker(PolicyProcessWorker&&) = delete;
    PolicyProcessWorker& operator=(PolicyProcessWorker&&) = delete;
    ~PolicyProcessWorker() noexcept = default;
    [[nodiscard]] Status start();
    [[nodiscard]] Response request(std::span<const std::byte> payload);
    [[nodiscard]] Response request_with_timeout_action(std::span<const std::byte> payload, TimeoutAction action);
    [[nodiscard]] Response request_with_hard_cancel(std::span<const std::byte> payload, std::stop_token token);
    [[nodiscard]] Status shutdown() { return worker_.shutdown(); }
    [[nodiscard]] Status shutdown_with_escalation(std::chrono::milliseconds grace) { return worker_.shutdown_with_escalation(grace); }
    [[nodiscard]] Status shutdown_with_deadlines(std::chrono::milliseconds grace, std::chrono::milliseconds reap) { return worker_.shutdown_with_deadlines(grace, reap); }
    [[nodiscard]] State state() const noexcept { return worker_.state(); }
    [[nodiscard]] std::optional<ProcessExit> exit() const noexcept { return worker_.exit(); }
private:
    const std::size_t capacity_, handshake_limit_;
    const ProcessPolicy policy_;
    const std::filesystem::path launcher_;
    ProcessWorker worker_;
};
}
