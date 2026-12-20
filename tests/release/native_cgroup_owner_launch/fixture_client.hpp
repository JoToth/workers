#pragma once
// PRIVATE TEST PROTOCOL ONLY. This is not a production authority or an OS adapter.
// Only the explicitly configured fixture build of the example includes this file.
#include <Workers/runtime/native_cgroup_owner_launch.hpp>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <climits>
#include <cstdlib>
#include <fcntl.h>
#include <poll.h>
#include <string_view>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace owner_fixture {
using namespace Workers::runtime;
inline constexpr std::string_view request = "WORKERS-OWNER-TEST/1 LAUNCH\n";
inline constexpr std::string_view success = "distinct_cgroup=1 memory_max=67108864 pids_max=1 fork_denied=1 pids_event=1 child_reaped=1 cgroup_removed=1\n";
class Adapter final : public OwnerLaunchAdapter {
 public:
  explicit Adapter(int fd) noexcept : fd_(fd) {}
  ~Adapter() override { if (fd_ >= 0) ::close(fd_); }
  Adapter(const Adapter&) = delete;
  Adapter& operator=(const Adapter&) = delete;
  OwnerLaunchResult request_launch() noexcept override {
    int type = 0; socklen_t size = sizeof(type);
    sockaddr_un peer{}; socklen_t peer_size = sizeof(peer);
    if (::getsockopt(fd_, SOL_SOCKET, SO_TYPE, &type, &size) || type != SOCK_STREAM ||
        ::getpeername(fd_, reinterpret_cast<sockaddr*>(&peer), &peer_size) || peer.sun_family != AF_UNIX)
      return {OwnerLaunchStatus::denied, EINVAL};
    if (::fcntl(fd_, F_SETFD, FD_CLOEXEC) < 0) return {OwnerLaunchStatus::denied, errno};
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(25);
    auto ready = [&](short events) -> int {
      for (;;) {
        auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
        if (left <= 0) return ETIMEDOUT;
        pollfd p{fd_, events, 0};
        int rc = ::poll(&p, 1, static_cast<int>(left));
        if (rc < 0 && errno == EINTR) continue;
        if (rc < 0) return errno;
        if (rc == 0) return ETIMEDOUT;
        if (p.revents & events) return 0;
        return EPIPE;
      }
    };
    std::size_t offset = 0;
    while (offset < request.size()) {
      if (const int err = ready(POLLOUT)) return {OwnerLaunchStatus::indeterminate, err};
      const auto n = ::send(fd_, request.data() + offset, request.size() - offset, MSG_NOSIGNAL | MSG_DONTWAIT);
      if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
      if (n <= 0) return {OwnerLaunchStatus::indeterminate, n == 0 ? EPIPE : errno};
      offset += static_cast<std::size_t>(n);
    }
    // Fixed fixture response; no caller-supplied path, PID, or command.
    for (char expected : success) {
      for (;;) {
        if (const int err = ready(POLLIN)) return {OwnerLaunchStatus::indeterminate, err};
        char actual{};
        const auto n = ::recv(fd_, &actual, 1, MSG_DONTWAIT);
        if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
        if (n != 1 || actual != expected) return {OwnerLaunchStatus::indeterminate, EPROTO};
        break;
      }
    }
    return {OwnerLaunchStatus::completed, 0};
  }
 private:
  int fd_;
};
inline int fixture_fd(const char* text) noexcept {
  if (!text) return -1;
  const std::string_view value(text);
  int fd = -1;
  const auto r = std::from_chars(value.data(), value.data()+value.size(), fd);
  return r.ec == std::errc{} && r.ptr == value.data()+value.size() && fd >= 3 ? fd : -1;
}
} // namespace owner_fixture
