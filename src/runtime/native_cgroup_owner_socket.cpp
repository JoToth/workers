#include <Workers/runtime/native_cgroup_owner_socket.hpp>

#include <array>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <limits>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace Workers::runtime {
namespace {
using Clock = std::chrono::steady_clock;
using Result = OwnerLaunchResult;
using Status = OwnerLaunchStatus;
constexpr std::array<unsigned char, 5> request{'W', 'O', 'L', '1', 1};
constexpr auto max_timeout = std::chrono::minutes(5);

bool matches(const ucred& cred, OwnerSocketPeer expected) noexcept {
  return cred.pid == expected.pid && cred.uid == expected.uid && cred.gid == expected.gid;
}

// Any received descriptors are closed even when the response is rejected.
bool reply_credentials(msghdr& msg, OwnerSocketPeer expected) noexcept {
  bool valid = !(msg.msg_flags & MSG_CTRUNC);
  bool seen = false;
  for (auto* c = CMSG_FIRSTHDR(&msg); c; c = CMSG_NXTHDR(&msg, c)) {
    if (c->cmsg_len < CMSG_LEN(0)) return false;
    if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS) {
      const auto bytes = c->cmsg_len - CMSG_LEN(0);
      for (std::size_t offset = 0; offset + sizeof(int) <= bytes; offset += sizeof(int)) {
        int received;
        std::memcpy(&received, CMSG_DATA(c) + offset, sizeof(received));
        ::close(received);
      }
      valid = false;
    } else if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_CREDENTIALS &&
               c->cmsg_len == CMSG_LEN(sizeof(ucred)) && !seen) {
      ucred actual{};
      std::memcpy(&actual, CMSG_DATA(c), sizeof(actual));
      seen = true;
      valid = valid && matches(actual, expected);
    } else {
      valid = false;
    }
  }
  return valid && seen;
}

int wait_ready(int fd, short events, Clock::time_point deadline) noexcept {
  for (;;) {
    const auto now = Clock::now();
    if (now >= deadline) return ETIMEDOUT;
    const auto left = std::chrono::ceil<std::chrono::milliseconds>(deadline - now);
    pollfd p{fd, events, 0};
    const int n = ::poll(&p, 1, static_cast<int>(left.count()));
    if (n < 0 && errno == EINTR) continue;
    if (n < 0) return errno;
    if (n == 0) return ETIMEDOUT;
    if (p.revents & events) return 0;
    if (p.revents & POLLNVAL) return EBADF;
    return EPIPE;
  }
}

Result decode(const std::array<unsigned char, 9>& reply) noexcept {
  for (std::size_t i = 0; i != 4; ++i)
    if (reply[i] != request[i]) return {Status::indeterminate, EPROTO};
  const auto error = (std::uint32_t(reply[5]) << 24) | (std::uint32_t(reply[6]) << 16) |
                     (std::uint32_t(reply[7]) << 8) | std::uint32_t(reply[8]);
  if (error > static_cast<std::uint32_t>(std::numeric_limits<int>::max()))
    return {Status::indeterminate, EPROTO};
  const int e = static_cast<int>(error);
  if (reply[4] == 0 && e == 0) return {Status::completed, 0};
  if (e > 0) {
    switch (reply[4]) {
      case 1: return {Status::denied, e};
      case 2: return {Status::failed, e};
      case 3: return {Status::indeterminate, e};
      default: break;
    }
  }
  return {Status::indeterminate, EPROTO};
}
} // namespace

NativeCgroupOwnerSocket::NativeCgroupOwnerSocket(
    int connected_fd, OwnerSocketPeer expected, std::chrono::milliseconds timeout) noexcept
    : timeout_(timeout), creator_(::getpid()), expected_(expected) {
  if (connected_fd < 0 || expected.pid <= 0 || expected.uid == static_cast<uid_t>(-1) ||
      expected.gid == static_cast<gid_t>(-1) || timeout.count() <= 0 || timeout > max_timeout) {
    setup_error_ = EINVAL;
    return;
  }
  fd_ = ::fcntl(connected_fd, F_DUPFD_CLOEXEC, 3);
  if (fd_ < 0) { setup_error_ = errno; return; }
  int type = 0;
  socklen_t len = sizeof(type);
  sockaddr_storage peer{};
  socklen_t peer_len = sizeof(peer);
  if (::getsockopt(fd_, SOL_SOCKET, SO_TYPE, &type, &len) < 0 ||
      ::getpeername(fd_, reinterpret_cast<sockaddr*>(&peer), &peer_len) < 0) {
    setup_error_ = errno;
    return;
  }
  if (len != sizeof(type) || type != SOCK_SEQPACKET || peer_len < sizeof(sa_family_t) ||
      peer.ss_family != AF_UNIX) { setup_error_ = EPROTOTYPE; return; }
  ucred cred{};
  len = sizeof(cred);
  if (::getsockopt(fd_, SOL_SOCKET, SO_PEERCRED, &cred, &len) < 0) {
    setup_error_ = errno;
    return;
  }
  if (len != sizeof(cred) || !matches(cred, expected)) {
    setup_error_ = EPERM;
    return;
  }
  const int enabled = 1;
  if (::setsockopt(fd_, SOL_SOCKET, SO_PASSCRED, &enabled, sizeof(enabled)) < 0)
    setup_error_ = errno;
}

NativeCgroupOwnerSocket::~NativeCgroupOwnerSocket() { if (fd_ >= 0) ::close(fd_); }

OwnerLaunchResult NativeCgroupOwnerSocket::request_launch() noexcept {
  if (::getpid() != creator_) return {Status::denied, EPERM};
  if (requested_.test_and_set(std::memory_order_acq_rel)) return {Status::denied, EALREADY};
  if (setup_error_) return {Status::denied, setup_error_};
  const auto deadline = Clock::now() + timeout_;
  for (;;) {
    if (const int err = wait_ready(fd_, POLLOUT, deadline)) return {Status::failed, err};
    const auto n = ::send(fd_, request.data(), request.size(), MSG_DONTWAIT | MSG_NOSIGNAL);
    if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
    if (n < 0) return {Status::failed, errno};
    if (n != static_cast<ssize_t>(request.size())) return {Status::indeterminate, EPROTO};
    break;
  }
  for (;;) {
    if (const int err = wait_ready(fd_, POLLIN, deadline)) return {Status::indeterminate, err};
    std::array<unsigned char, 9> reply{};
    iovec iov{reply.data(), reply.size()};
    alignas(cmsghdr) std::array<unsigned char, CMSG_SPACE(sizeof(ucred)) + CMSG_SPACE(sizeof(int))> control{};
    msghdr msg{};
    msg.msg_control = control.data();
    msg.msg_controllen = control.size();
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    const auto n = ::recvmsg(fd_, &msg, MSG_DONTWAIT | MSG_TRUNC | MSG_CMSG_CLOEXEC);
    if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
    if (n < 0) return {Status::indeterminate, errno};
    const bool authenticated = reply_credentials(msg, expected_);
    if (n != static_cast<ssize_t>(reply.size()) || (msg.msg_flags & MSG_TRUNC) || !authenticated)
      return {Status::indeterminate, EPROTO};
    return decode(reply);
  }
}
} // namespace Workers::runtime
