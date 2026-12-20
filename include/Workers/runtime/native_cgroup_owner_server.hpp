#pragma once

#include <Workers/runtime/native_cgroup_owner_socket.hpp>

namespace Workers::runtime {

// A single operation explicitly granted by the policy owner at startup.
// No request data is passed to the operation. The owner is responsible for
// authorization, placement within applicable aggregate limits, deadlines and
// cleanup. Return completed only when the operation and cleanup are confirmed.
class OwnerLaunchOperation {
 public:
  virtual ~OwnerLaunchOperation() = default;
  [[nodiscard]] virtual OwnerLaunchResult execute(
      std::chrono::steady_clock::time_point deadline) noexcept = 0;
};

// One connected local endpoint, one expected requester, one fixed operation.
// Trusted owner startup must establish the endpoint, select the requester and
// authorize the operation independently of the socket credentials. This class
// grants no privileges, creates no cgroups, and accepts no commands or paths.
// The borrowed descriptor remains owned by the caller. Construct before the
// requester sends, do not share the channel, and never reuse it or this object
// after fork. The operation must outlive the server and honor its deadline;
// the server cannot forcibly cancel an owner-supplied operation.
class NativeCgroupOwnerServer final {
 public:
  NativeCgroupOwnerServer(int connected_fd, OwnerSocketPeer requester,
                          OwnerLaunchOperation& operation,
                          std::chrono::milliseconds timeout) noexcept;
  ~NativeCgroupOwnerServer();
  NativeCgroupOwnerServer(const NativeCgroupOwnerServer&) = delete;
  NativeCgroupOwnerServer& operator=(const NativeCgroupOwnerServer&) = delete;
  // Result describes the operation and report delivery. Rejected unauthenticated
  // requests receive no reply. A failed delivery after execution is indeterminate.
  [[nodiscard]] OwnerLaunchResult serve_once() noexcept;
 private:
  OwnerLaunchOperation& operation_;
  int fd_ = -1;
  int setup_error_ = 0;
  pid_t creator_ = 0;
  OwnerSocketPeer requester_{};
  std::chrono::milliseconds timeout_{};
  std::atomic_flag served_ = ATOMIC_FLAG_INIT;
};

} // namespace Workers::runtime
