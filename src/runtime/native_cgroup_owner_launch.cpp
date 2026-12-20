#include <Workers/runtime/native_cgroup_owner_launch.hpp>
#include <cerrno>

namespace Workers::runtime {
OwnerLaunchResult NativeCgroupOwnerLaunch::launch() noexcept {
  if (requested_.test_and_set(std::memory_order_acq_rel))
    return {OwnerLaunchStatus::denied, EALREADY};
  const auto result = adapter_.request_launch();
  switch (result.status) {
    case OwnerLaunchStatus::completed:
      if (result.error == 0) return result;
      break;
    case OwnerLaunchStatus::denied:
    case OwnerLaunchStatus::failed:
    case OwnerLaunchStatus::indeterminate:
      if (result.error > 0) return result;
      break;
  }
  return {OwnerLaunchStatus::indeterminate, EPROTO};
}
} // namespace Workers::runtime
