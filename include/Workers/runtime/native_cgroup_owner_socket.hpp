#pragma once

#include <Workers/runtime/native_cgroup_owner_launch.hpp>
#include <chrono>
#include <sys/types.h>

namespace Workers::runtime {

// Expected connection-time Linux credentials, supplied by trusted startup
// configuration. They identify a peer, not its authority to grant placement.
struct OwnerSocketPeer {
  pid_t pid;
  uid_t uid;
  gid_t gid;
};

// One fixed-workload request over a fresh, exclusively used, connected local
// SOCK_SEQPACKET channel. The caller must establish the channel and authorize
// the actual policy owner independently; credentials are an additional check.
// Duplicates the borrowed descriptor with CLOEXEC; never owns the original.
// Enables SO_PASSCRED on this socket to check each reply against the expected
// peer, not just the connection-time identity.
// The owner, not this transport, is responsible for placement and cleanup.
// Neither a successful reply nor SO_PEERCRED is kernel cgroup attestation.
// The caller must keep the original descriptor valid during construction and
// must not read/write the channel concurrently, reuse it for another launch,
// queue replies before a request, or transfer it to another peer.
class NativeCgroupOwnerSocket final : public OwnerLaunchAdapter {
 public:
  NativeCgroupOwnerSocket(int connected_fd, OwnerSocketPeer expected,
                          std::chrono::milliseconds timeout) noexcept;
  ~NativeCgroupOwnerSocket() override;
  NativeCgroupOwnerSocket(const NativeCgroupOwnerSocket&) = delete;
  NativeCgroupOwnerSocket& operator=(const NativeCgroupOwnerSocket&) = delete;
  [[nodiscard]] OwnerLaunchResult request_launch() noexcept override;

 private:
  int fd_ = -1;
  int setup_error_ = 0;
  std::chrono::milliseconds timeout_{};
  pid_t creator_ = 0;
  OwnerSocketPeer expected_{};
  std::atomic_flag requested_ = ATOMIC_FLAG_INIT;
};

} // namespace Workers::runtime
