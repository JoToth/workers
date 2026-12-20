#pragma once

#include <Workers/process/process_worker.hpp>

namespace Workers::process {

// Payload reservations, excluding the fixed wire header, receiver scratch
// (at most one frame), allocation overhead and caller-owned response buffers.
struct IpcLimits {
    std::size_t max_queued_outbound_bytes{64u * 1024u * 1024u};
    std::size_t max_queued_inbound_bytes{64u * 1024u * 1024u};
    std::size_t max_in_flight_requests{64};
    std::size_t max_handshake_size{4096};
};

// A request deadline after complete transmission can retire the worker or
// return a timeout while leaving the operation running. This choice applies
// only to the response wait, not to transport or framing failure.
enum class TimeoutAction { terminate_worker, keep_worker };

// Opt-in conservative admission: each call reserves one maximum frame per
// direction until its result is collected. A zero capacity or invalid
// handshake ceiling fails start before spawn. The legacy worker is unchanged
// in layout and default policy; both APIs share its lifecycle and transport.
class ConfiguredProcessWorker final {
public:
    explicit ConfiguredProcessWorker(ProcessSpec spec, IpcLimits limits);
    ConfiguredProcessWorker(const ConfiguredProcessWorker&) = delete;
    ConfiguredProcessWorker& operator=(const ConfiguredProcessWorker&) = delete;
    ConfiguredProcessWorker(ConfiguredProcessWorker&&) = delete;
    ConfiguredProcessWorker& operator=(ConfiguredProcessWorker&&) = delete;
    ~ConfiguredProcessWorker() noexcept = default;

    [[nodiscard]] Status start();
    [[nodiscard]] Response request(std::span<const std::byte> payload);
    // keep_worker retains the admission slot until a late response is discarded
    // or the worker exits. The operation may still have application side effects.
    [[nodiscard]] Response request_with_timeout_action(std::span<const std::byte> payload, TimeoutAction action);
    // Explicit hard cancellation: an admitted cancellation retires this worker.
    [[nodiscard]] Response request_with_hard_cancel(std::span<const std::byte> payload, std::stop_token token);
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
