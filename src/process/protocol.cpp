#include "protocol.hpp"
#include <array>
#include <algorithm>
#include <cerrno>
#include <climits>
#include <new>
#include <cstring>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace Workers::process::detail {
namespace {
using Clock = std::chrono::steady_clock;
Status transfer(int fd, std::byte* data, std::size_t size, bool writing, Clock::time_point deadline, std::size_t* transferred = nullptr,
                ProgressProbe progress_probe = nullptr, void* context = nullptr) {
    if (transferred) *transferred = 0;
    if (fd < 0) return {ErrorCode::transport_error, "invalid IPC descriptor"};
    while (size) {
        if (progress_probe && !progress_probe(context)) return {ErrorCode::worker_exited, {}};
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now());
        if (Clock::now() >= deadline) return {ErrorCode::request_timeout, "IPC deadline exceeded"};
        pollfd pfd{fd, static_cast<short>(writing ? POLLOUT : POLLIN), 0};
        const int timeout = static_cast<int>(std::clamp<std::int64_t>(remaining.count() + 1, 1, progress_probe ? 50 : INT_MAX));
        const int ready = ::poll(&pfd, 1, timeout);
        if (ready == 0) continue;
        if (ready < 0) { if (errno == EINTR) continue; return {ErrorCode::transport_error, std::strerror(errno)}; }
        if (pfd.revents & POLLNVAL) return {ErrorCode::transport_error, "invalid IPC descriptor"};
        if (pfd.revents & POLLERR) return {ErrorCode::transport_error, "IPC socket error"};
        const ssize_t n = writing ? ::send(fd, data, size, MSG_NOSIGNAL | MSG_DONTWAIT)
                                  : ::recv(fd, data, size, MSG_DONTWAIT);
        if (n == 0) return {ErrorCode::transport_error, "IPC peer closed channel"};
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
            return {ErrorCode::transport_error, std::strerror(errno)};
        }
        data += n;
        size -= static_cast<std::size_t>(n);
        if (transferred) *transferred += static_cast<std::size_t>(n);
    }
    return {};
}
void put16(std::byte* p, std::uint16_t value) { for (int i=0;i<2;++i) p[i]=std::byte((value>>(8*i))&0xff); }
void put32(std::byte* p, std::uint32_t value) { for (int i=0;i<4;++i) p[i]=std::byte((value>>(8*i))&0xff); }
void put64(std::byte* p, std::uint64_t value) { for (int i=0;i<8;++i) p[i]=std::byte((value>>(8*i))&0xff); }
std::uint64_t get(const std::byte* p, int width) { std::uint64_t v=0; for(int i=0;i<width;++i) v |= std::uint64_t(std::to_integer<unsigned>(p[i])) << (i*8); return v; }
} // namespace
Status write_frame(int fd, const Frame& frame, Clock::time_point deadline) {
    if (frame.payload.size() > UINT32_MAX) return {ErrorCode::resource_limit, "payload too large"};
    std::array<std::byte, header_size> h{};
    put16(h.data(), version);
    put16(h.data()+2, static_cast<std::uint16_t>(frame.type));
    put32(h.data()+4, static_cast<std::uint32_t>(frame.payload.size()));
    put64(h.data()+8, frame.id);
    if (auto result = transfer(fd, h.data(), h.size(), true, deadline); !result) return result;
    auto result = transfer(fd, const_cast<std::byte*>(frame.payload.data()), frame.payload.size(), true, deadline);
    return result;
}
Status read_frame(int fd, Frame& frame, std::size_t max_payload, Clock::time_point deadline) {
    return read_frame(fd, frame, max_payload, deadline, nullptr, nullptr);
}
Status read_frame(int fd, Frame& frame, std::size_t max_payload, Clock::time_point deadline,
                  ProgressProbe progress_probe, void* context) {
    std::array<std::byte, header_size> h{};
    std::size_t header_bytes = 0;
    if (auto result = transfer(fd, h.data(), h.size(), false, deadline, &header_bytes, progress_probe, context); !result) {
        if (header_bytes != 0 && result.code == ErrorCode::transport_error)
            return {ErrorCode::protocol_error, "truncated frame header"};
        return result;
    }
    if (get(h.data(),2) != version) return {ErrorCode::protocol_error, "incompatible protocol version"};
    const auto raw_type = get(h.data()+2,2);
    if (raw_type < 1 || raw_type > 5) return {ErrorCode::protocol_error, "unknown frame type"};
    const auto length = get(h.data()+4,4);
    if (length > max_payload) return {ErrorCode::resource_limit, oversized_frame_diagnostic};
    if (raw_type == static_cast<std::uint16_t>(Type::cancel) && (length != 0 || get(h.data()+8,8) == 0))
        return {ErrorCode::protocol_error, "malformed cancellation frame"};
    frame.type = static_cast<Type>(raw_type);
    frame.id = get(h.data()+8,8);
    try { frame.payload.resize(static_cast<std::size_t>(length)); }
    catch (const std::bad_alloc&) {
        // The header has been consumed; the caller must retire this stream.
        // Avoid allocating a diagnostic while handling allocation failure.
        frame.payload.clear();
        return {ErrorCode::resource_limit, {}};
    }
    if (auto result = transfer(fd, frame.payload.data(), frame.payload.size(), false, deadline, nullptr, progress_probe, context); !result) {
        if (result.code == ErrorCode::transport_error) return {ErrorCode::protocol_error, "truncated frame"};
        return result;
    }
    return {};
}
} // namespace Workers::process::detail
