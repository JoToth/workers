#include <Workers/runtime/native_cgroup_owner_server.hpp>

#include <array>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace Workers::runtime {
namespace {
using Clock = std::chrono::steady_clock;
using Status = OwnerLaunchStatus;
using Result = OwnerLaunchResult;
constexpr std::array<unsigned char, 5> request{'W','O','L','1',1};

// SCM_RIGHTS is never accepted. The kernel closes descriptors that do not fit
// in the ancillary buffer; close every descriptor that was actually delivered.
bool authenticated(msghdr& msg, OwnerSocketPeer expected) noexcept {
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
      valid = valid && actual.pid == expected.pid && actual.uid == expected.uid && actual.gid == expected.gid;
    } else {
      valid = false;
    }
  }
  return valid && seen;
}

int ready(int fd, short events, Clock::time_point deadline) noexcept {
  for (;;) {
    const auto now = Clock::now();
    if (now >= deadline) return ETIMEDOUT;
    const auto left = std::chrono::ceil<std::chrono::milliseconds>(deadline - now);
    pollfd p{fd, events, 0};
    const auto n = ::poll(&p, 1, static_cast<int>(left.count()));
    if (n < 0 && errno == EINTR) continue;
    if (n < 0) return errno;
    if (n == 0) return ETIMEDOUT;
    if (p.revents & events) return 0;
    if (p.revents & POLLNVAL) return EBADF;
    return EPIPE;
  }
}

Result validated(Result r) noexcept {
  switch (r.status) {
    case Status::completed: if (!r.error) return r; break;
    case Status::denied:
    case Status::failed:
    case Status::indeterminate: if (r.error > 0) return r; break;
  }
  return {Status::indeterminate, EPROTO};
}

std::array<unsigned char,9> encode(Result r) noexcept {
  unsigned char kind = 3;
  switch (r.status) {
    case Status::completed: kind=0; break;
    case Status::denied: kind=1; break;
    case Status::failed: kind=2; break;
    case Status::indeterminate: break;
  }
  const auto e=static_cast<std::uint32_t>(r.error);
  return {'W','O','L','1',kind,static_cast<unsigned char>(e>>24),
          static_cast<unsigned char>(e>>16),static_cast<unsigned char>(e>>8),
          static_cast<unsigned char>(e)};
}
} // namespace

NativeCgroupOwnerServer::NativeCgroupOwnerServer(
    int connected_fd, OwnerSocketPeer requester, OwnerLaunchOperation& operation,
    std::chrono::milliseconds timeout) noexcept
    : operation_(operation), creator_(::getpid()), requester_(requester), timeout_(timeout) {
  if (connected_fd < 0 || requester.pid <= 0 || requester.uid == static_cast<uid_t>(-1) ||
      requester.gid == static_cast<gid_t>(-1) || timeout.count() <= 0 || timeout > std::chrono::minutes(5)) {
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
  const int enabled = 1;
  if (::setsockopt(fd_, SOL_SOCKET, SO_PASSCRED, &enabled, sizeof(enabled)) < 0)
    setup_error_ = errno;
}

NativeCgroupOwnerServer::~NativeCgroupOwnerServer() { if (fd_ >= 0) ::close(fd_); }

OwnerLaunchResult NativeCgroupOwnerServer::serve_once() noexcept {
  if (::getpid() != creator_) return {Status::denied, EPERM};
  if (served_.test_and_set(std::memory_order_acq_rel)) return {Status::denied, EALREADY};
  if (setup_error_) return {Status::denied, setup_error_};
  const auto deadline = Clock::now() + timeout_;
  for (;;) {
    if (const int err = ready(fd_, POLLIN, deadline)) return {Status::failed, err};
    std::array<unsigned char,5> bytes{};
    iovec iov{bytes.data(), bytes.size()};
    alignas(cmsghdr) std::array<unsigned char,CMSG_SPACE(sizeof(ucred))+CMSG_SPACE(sizeof(int)*4)> control{};
    msghdr msg{};
    msg.msg_control = control.data();
    msg.msg_controllen = control.size();
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    const auto n = ::recvmsg(fd_, &msg, MSG_DONTWAIT | MSG_TRUNC | MSG_CMSG_CLOEXEC);
    if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
    if (n < 0) return {Status::failed, errno};
    const bool authorized = authenticated(msg, requester_);
    if (!authorized || n != static_cast<ssize_t>(request.size()) || (msg.msg_flags & MSG_TRUNC) || bytes != request)
      return {Status::denied, EPROTO};
    break;
  }
  if (Clock::now() >= deadline) return {Status::failed, ETIMEDOUT};
  const auto result = validated(operation_.execute(deadline));
  const auto reply = encode(result);
  for (;;) {
    if (const int err = ready(fd_, POLLOUT, deadline)) return {Status::indeterminate, err};
    const auto n = ::send(fd_, reply.data(), reply.size(), MSG_DONTWAIT | MSG_NOSIGNAL);
    if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
    if (n < 0) return {Status::indeterminate, errno};
    if (n != static_cast<ssize_t>(reply.size())) return {Status::indeterminate, EPROTO};
    return result;
  }
}
} // namespace Workers::runtime
