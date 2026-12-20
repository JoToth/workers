#pragma once

#include <string>
#include <sys/types.h>

namespace Workers::runtime {

// Explicit process-wide startup transaction for a fresh, OS-delegated v2
// domain, exclusively managed by the caller for this transaction. No privilege
// acquisition. Call before starting threads/children;
// serialize calls on this object, and close only after all worker cgroups
// are removed. A failed close leaves the transaction reserved for retry.
// This object is not transferable or usable after fork in the child.
class NativeCgroupBootstrap final {
 public:
  NativeCgroupBootstrap() = default;
  ~NativeCgroupBootstrap();
  NativeCgroupBootstrap(const NativeCgroupBootstrap&) = delete;
  NativeCgroupBootstrap& operator=(const NativeCgroupBootstrap&) = delete;

  // 0 on success; otherwise a positive errno. On failure cleanup is attempted;
  // cleanup_errno() reports a rollback failure separately. A failed rollback
  // must be treated as fatal or explicitly retried with close(). Destruction
  // is best-effort; explicit close is required for observable cleanup.
  [[nodiscard]] int acquire();
  [[nodiscard]] int close() noexcept;
  [[nodiscard]] int cleanup_errno() const noexcept { return cleanup_errno_; }
  // Only nonempty following a successful acquisition, until close is called.
  [[nodiscard]] const std::string& root() const noexcept { return root_; }

 private:
  int root_fd_ = -1;
  int runner_fd_ = -1;
  pid_t owner_ = 0;
  bool created_ = false;
  bool controller_attempt_ = false;
  int cleanup_errno_ = 0;
  char runner_[64]{};
  std::string root_;
};

} // namespace Workers::runtime
