#pragma once
#include <Workers/process/configured_process_worker.hpp>

namespace Workers::process {

// Opt-in local worker requiring the cooperative cancellation capability at READY.
// A cancelled admitted request retains its reservation until a terminal peer
// response or retirement. Cancellation does not undo application side effects.
class CooperativeProcessWorker final {
public:
    explicit CooperativeProcessWorker(ProcessSpec spec, IpcLimits limits);
    CooperativeProcessWorker(const CooperativeProcessWorker&) = delete;
    CooperativeProcessWorker& operator=(const CooperativeProcessWorker&) = delete;
    CooperativeProcessWorker(CooperativeProcessWorker&&) = delete;
    CooperativeProcessWorker& operator=(CooperativeProcessWorker&&) = delete;
    ~CooperativeProcessWorker() noexcept = default;

    [[nodiscard]] Status start();
    [[nodiscard]] Response request(std::span<const std::byte> payload, std::stop_token token = {});
    [[nodiscard]] Status shutdown() { return worker_.shutdown(); }
    [[nodiscard]] Status shutdown_with_escalation(std::chrono::milliseconds termination_grace) { return worker_.shutdown_with_escalation(termination_grace); }
    [[nodiscard]] Status shutdown_with_deadlines(std::chrono::milliseconds termination_grace, std::chrono::milliseconds reap_timeout) { return worker_.shutdown_with_deadlines(termination_grace, reap_timeout); }
    [[nodiscard]] State state() const noexcept { return worker_.state(); }
    [[nodiscard]] std::optional<ProcessExit> exit() const noexcept { return worker_.exit(); }
private:
    const std::size_t capacity_;
    const std::size_t handshake_limit_;
    ProcessWorker worker_;
};

} // namespace Workers::process
