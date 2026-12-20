// Test-only adapter for the already authorized host fixture. Not an installed
// authority, not a public C ABI, and never linked into libWorkers.
#include <Workers/runtime/native_cgroup_owner_server.hpp>
#include <cerrno>
using namespace Workers::runtime;
namespace {
using Callback = int (*)(void*);
class FixtureOperation final : public OwnerLaunchOperation {
 public:
  FixtureOperation(Callback fn, void* context) : fn_(fn), context_(context) {}
  OwnerLaunchResult execute(std::chrono::steady_clock::time_point deadline) noexcept override {
    if (std::chrono::steady_clock::now() >= deadline) return {OwnerLaunchStatus::failed, ETIMEDOUT};
    ++calls;
    int err = fn_(context_);
    if (err == 0) return {OwnerLaunchStatus::completed, 0};
    return {OwnerLaunchStatus::indeterminate, err > 0 ? err : EIO};
  }
  int calls = 0;
 private:
  Callback fn_;
  void* context_;
};
}
extern "C" int workers_test_owner_server(int fd, pid_t pid, uid_t uid, gid_t gid,
                                          Callback ready, Callback operation, void* ctx,
                                          int* calls, int* status, int* error) noexcept {
  if (!ready || !operation || !calls || !status || !error) return EINVAL;
  *calls=0;
  FixtureOperation action(operation, ctx);
  NativeCgroupOwnerServer owner(fd, {pid, uid, gid}, action, std::chrono::seconds(30));
  const int setup = ready(ctx);
  if (setup) return setup;
  const auto r=owner.serve_once();
  *calls=action.calls; *status=static_cast<int>(r.status); *error=r.error;
  return 0;
}
