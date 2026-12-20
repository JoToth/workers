#pragma once

#include <Workers/process/process_worker.hpp>

// Repository-only legacy wire peer for historical regressions and examples.
// Not part of the installed library or the execution API.

namespace Workers::process {

// A child launched by the Workers process runtime may opt into CANCEL events.
// This choice must agree with the parent worker's handshake contract.
enum class ChildMode { basic, cooperative_cancellation };
enum class ChildEventKind { none, request, cancel, shutdown };
struct ChildEvent {
    Status status;
    ChildEventKind kind{ChildEventKind::none};
    std::uint64_t id{};
    ByteBuffer payload;
};
struct LegacyRequestReplyPeerLimits {
    std::size_t max_frame_size{1024 * 1024};
    std::size_t max_in_flight_requests{64};
};

// Single-owner, single-threaded child-side IPC. Use only in a child launched
// by Workers. start() adopts the inherited runtime endpoint; no raw descriptor
// or wire-format details are exposed. A failed transfer retires the channel.
// There is no background dispatch, queue, or automatic application cancellation.
class LegacyRequestReplyPeer final {
public:
    using Deadline = std::chrono::steady_clock::time_point;
    explicit LegacyRequestReplyPeer(LegacyRequestReplyPeerLimits limits = {});
    LegacyRequestReplyPeer(const LegacyRequestReplyPeer&) = delete;
    LegacyRequestReplyPeer& operator=(const LegacyRequestReplyPeer&) = delete;
    LegacyRequestReplyPeer(LegacyRequestReplyPeer&&) = delete;
    LegacyRequestReplyPeer& operator=(LegacyRequestReplyPeer&&) = delete;
    ~LegacyRequestReplyPeer() noexcept;

    [[nodiscard]] Status start(ChildMode mode, Deadline deadline);
    // A receive deadline retires the session, even if no bytes were received.
    // An accepted cancel is advisory; reply exactly once when work is settled.
    // Late cancellation of an already replied request is consumed internally.
    // A shutdown event closes the session and abandons outstanding requests.
    [[nodiscard]] ChildEvent receive(Deadline deadline);
    // Invalid IDs and oversize payloads are refused before transmission.
    // Payload is caller-owned until moved into this operation; no output queue.
    [[nodiscard]] Status reply(std::uint64_t id, ByteBuffer payload, Deadline deadline);
private:
    void retire() noexcept;
    [[nodiscard]] ChildEvent fail_receive(Status status) noexcept;
    LegacyRequestReplyPeerLimits limits_;
    std::vector<std::uint64_t> pending_;
    ChildMode mode_{ChildMode::basic};
    bool started_{false};
    int fd_{-1};
};

} // namespace Workers::process

#include "../../src/process/protocol.hpp"
#include <algorithm>
#include <fcntl.h>
#include <new>
#include <sys/socket.h>
#include <unistd.h>
#include <utility>

namespace Workers::process {
inline LegacyRequestReplyPeer::LegacyRequestReplyPeer(LegacyRequestReplyPeerLimits limits) : limits_(limits) {}
inline LegacyRequestReplyPeer::~LegacyRequestReplyPeer() noexcept { retire(); }
inline void LegacyRequestReplyPeer::retire() noexcept {
    if (fd_ >= 0) (void)::close(std::exchange(fd_, -1));
    pending_.clear();
}
inline ChildEvent LegacyRequestReplyPeer::fail_receive(Status status) noexcept {
    retire();
    return {std::move(status), ChildEventKind::none, 0, {}};
}
inline Status LegacyRequestReplyPeer::start(ChildMode mode, Deadline deadline) {
    if (started_) return {ErrorCode::invalid_configuration, "child channel already started"};
    started_ = true;
    if (limits_.max_frame_size == 0 || limits_.max_frame_size > UINT32_MAX ||
        limits_.max_in_flight_requests == 0 || limits_.max_in_flight_requests > 65536 ||
        (mode != ChildMode::basic && mode != ChildMode::cooperative_cancellation))
        return {ErrorCode::invalid_configuration, "invalid child channel configuration"};
    constexpr int endpoint = 3;
    int type = 0;
    socklen_t size = sizeof(type);
    if (::getsockopt(endpoint, SOL_SOCKET, SO_TYPE, &type, &size) != 0 || type != SOCK_STREAM)
        return {ErrorCode::transport_error, "missing runtime stream endpoint"};
    fd_ = endpoint;
    if (::fcntl(fd_, F_SETFD, FD_CLOEXEC) < 0) {
        retire();
        return {ErrorCode::transport_error, "cannot protect runtime endpoint on exec"};
    }
    mode_ = mode;
    try {
        pending_.reserve(limits_.max_in_flight_requests);
        ByteBuffer capability;
        if (mode_ == ChildMode::cooperative_cancellation) capability.push_back(detail::cooperative_ready);
        auto status = detail::write_frame(fd_, {detail::Type::ready, 0, std::move(capability)}, deadline);
        if (!status) retire();
        return status;
    } catch (const std::bad_alloc&) {
        retire();
        return {ErrorCode::resource_limit, {}};
    } catch (...) {
        retire();
        throw;
    }
}
inline ChildEvent LegacyRequestReplyPeer::receive(Deadline deadline) {
    if (fd_ < 0) return {{ErrorCode::transport_error, "child channel is not open"}, ChildEventKind::none, 0, {}};
    try {
        for (;;) {
            detail::Frame frame{};
            auto status = detail::read_frame(fd_, frame, limits_.max_frame_size, deadline);
            if (!status) return fail_receive(std::move(status));
            const auto found = std::find(pending_.begin(), pending_.end(), frame.id);
            if (frame.type == detail::Type::request && frame.id != 0 && found == pending_.end()) {
                if (pending_.size() == limits_.max_in_flight_requests)
                    return fail_receive({ErrorCode::resource_limit, "child pending limit exhausted"});
                pending_.push_back(frame.id);
                return {{}, ChildEventKind::request, frame.id, std::move(frame.payload)};
            }
            if (frame.type == detail::Type::cancel && mode_ == ChildMode::cooperative_cancellation &&
                frame.id != 0 && frame.payload.empty()) {
                if (found == pending_.end()) continue;
                return {{}, ChildEventKind::cancel, frame.id, {}};
            }
            if (frame.type == detail::Type::shutdown && frame.id == 0 && frame.payload.empty()) {
                retire();
                return {{}, ChildEventKind::shutdown, 0, {}};
            }
            return fail_receive({ErrorCode::protocol_error, "unexpected child channel frame"});
        }
    } catch (...) {
        retire();
        throw;
    }
}
inline Status LegacyRequestReplyPeer::reply(std::uint64_t id, ByteBuffer payload, Deadline deadline) {
    if (fd_ < 0) return {ErrorCode::transport_error, "child channel is not open"};
    const auto found = std::find(pending_.begin(), pending_.end(), id);
    if (found == pending_.end()) return {ErrorCode::invalid_configuration, "unknown or already replied request"};
    if (payload.size() > limits_.max_frame_size) return {ErrorCode::resource_limit, "response exceeds child frame limit"};
    try {
        auto status = detail::write_frame(fd_, {detail::Type::response, id, std::move(payload)}, deadline);
        if (!status) retire();
        else pending_.erase(found);
        return status;
    } catch (...) {
        retire();
        throw;
    }
}
} // namespace Workers::process
