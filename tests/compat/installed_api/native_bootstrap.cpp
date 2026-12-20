#include <Workers/runtime/native_cgroup_bootstrap.hpp>
int main() {
  Workers::runtime::NativeCgroupBootstrap bootstrap;
  // The generic installed consumer must never change the caller's cgroup.
  return !bootstrap.root().empty() || bootstrap.cleanup_errno() || bootstrap.close() ? 1 : 0;
}
