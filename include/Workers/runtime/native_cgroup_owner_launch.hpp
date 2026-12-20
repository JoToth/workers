#pragma once

#include <atomic>

namespace Workers::runtime {

// A report from an explicitly configured policy owner, not kernel attestation.
enum class OwnerLaunchStatus { completed, denied, failed, indeterminate };
struct OwnerLaunchResult {
  OwnerLaunchStatus status;
  int error;
};

// The embedding application must establish trust and authorization with the
// actual policy owner before supplying this adapter. It represents one fixed,
// authorized workload. The adapter owns deadlines, lifecycle, and cleanup;
// it must report indeterminate if completion or cleanup cannot be established.
// This interface grants no privileges and cannot migrate the requester.
class OwnerLaunchAdapter {
 public:
  virtual ~OwnerLaunchAdapter() = default;
  [[nodiscard]] virtual OwnerLaunchResult request_launch() noexcept = 0;
};

// One-shot, synchronous owner-mediated launch, distinct from in-place bootstrap.
// No root or PID is published. A completed result is an owner report only.
// The adapter must outlive the session and its calls. Never reuse after fork.
class NativeCgroupOwnerLaunch final {
 public:
  explicit NativeCgroupOwnerLaunch(OwnerLaunchAdapter& adapter) noexcept : adapter_(adapter) {}
  NativeCgroupOwnerLaunch(const NativeCgroupOwnerLaunch&) = delete;
  NativeCgroupOwnerLaunch& operator=(const NativeCgroupOwnerLaunch&) = delete;
  [[nodiscard]] OwnerLaunchResult launch() noexcept;
 private:
  OwnerLaunchAdapter& adapter_;
  std::atomic_flag requested_ = ATOMIC_FLAG_INIT;
};

} // namespace Workers::runtime
