#pragma once

#include <Workers/runtime/supervisor.hpp>

#include <cstdint>
#include <initializer_list>
#include <sys/types.h>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace Workers::runtime {

// A declaration of requested enforcement is NOT evidence of kernel enforcement.
enum class IsolationRequirement {
  user_namespace, mount_namespace, pid_namespace, network_namespace,
  seccomp_filter, close_inherited_fds, cgroup_v2, close_unlisted_fds
};
enum class FeatureAvailability { available, unavailable, permission_denied };
enum class PolicyDecision { allowed, denied, unsupported };
enum class LaunchStatus { enforced, denied, unsupported, setup_failed };

struct IsolationPolicy {
  std::set<IsolationRequirement> mandatory;
  std::set<std::string> forbidden_host_paths;
  bool network_egress_denied = false;
  std::optional<std::uint64_t> maximum_processes;
  std::optional<std::uint64_t> maximum_memory_bytes;
  std::optional<std::pair<int, int>> syscall_denial;
  // Optional prepared image-root request. Nonexistent/unverified images are
  // rejected; the default mount profile uses a fresh empty tmpfs root.
  std::optional<std::string> private_root_source;
  // Explicit opt-in. A mount namespace alone preserves the legacy mount-only
  // profile; it does NOT imply pivot_root or a PID namespace.
  bool private_root_enabled = false;
  // Child-side FD numbers permitted for explicit IPC mappings (>= 3).
  // Empty by default. A registered ancestor may only be narrowed.
  std::set<int> allowed_ipc_fds;
  // Explicitly select scoped closure instead of unconditional FD closure.
  void allow_ipc_fd(int target) {
    allowed_ipc_fds.insert(target);
    mandatory.erase(IsolationRequirement::close_inherited_fds);
    require(IsolationRequirement::close_unlisted_fds);
  }
  void enable_private_root() {
    private_root_enabled = true;
    require(IsolationRequirement::mount_namespace);
  }

  void require(IsolationRequirement requirement) { mandatory.insert(requirement); }
  void set_private_root(std::string root) {
    private_root_source = std::move(root);
    enable_private_root();
  }
  void deny_syscall(int number, int error) {
    syscall_denial = std::pair{number, error};
    require(IsolationRequirement::seccomp_filter);
  }
  void forbid_host_path(std::string path) {
    forbidden_host_paths.insert(std::move(path));
    require(IsolationRequirement::mount_namespace);
  }
  void deny_network_egress() {
    network_egress_denied = true;
    require(IsolationRequirement::network_namespace);
  }
  void restrict_process_count(std::uint64_t limit) {
    maximum_processes = limit;
    require(IsolationRequirement::cgroup_v2);
  }
  void restrict_memory_bytes(std::uint64_t limit) {
    maximum_memory_bytes = limit;
    require(IsolationRequirement::cgroup_v2);
  }
};

struct FdMapping {
  int source; // borrowed parent FD; keep open/stable until launch returns
  int target; // child FD >= 3, unique per launch
};
struct LaunchOptions {
  std::vector<FdMapping> inherited_fds;
};

struct LaunchResult {
  LaunchStatus status;
  std::optional<int> child_pid;
  std::set<IsolationRequirement> enforced_restrictions;
  // Actual mapped child FD numbers, sorted; empty on failure. No assertion
  // about the peer's behavior or subsequent application-created descriptors.
  std::vector<int> inherited_ipc_fds;
};

// Mandatory kernel protections fail closed. A mount namespace alone uses the
// legacy namespace/masking path. Explicit private-root policy opts in to a
// fresh empty tmpfs; dynamic images are not silently granted host libraries.
class LinuxIsolation final {
 public:
  explicit LinuxIsolation(Supervisor& supervisor) : supervisor_(supervisor) {}
  ~LinuxIsolation();
  LinuxIsolation(const LinuxIsolation&) = delete;
  LinuxIsolation& operator=(const LinuxIsolation&) = delete;

  // Read-only kernel-interface discovery; presence is NOT usability or isolation.
  [[nodiscard]] bool kernel_interface_visible(IsolationRequirement requirement) const;
  [[nodiscard]] FeatureAvailability probe(IsolationRequirement requirement) const;
  [[nodiscard]] PolicyDecision validate(DomainHandle parent, DomainHandle child,
                                        const IsolationPolicy& policy) const;
  // Registered restrictions constrain the domain itself (including root)
  // and its descendants. Subsequent requests may only preserve or narrow them.
  [[nodiscard]] bool set_policy(DomainHandle domain, const IsolationPolicy& policy);
  // Optional application-provided delegated cgroup v2 root. Must be an
  // existing owned descendant or immediately enclosing delegated parent
  // of the caller's runner leaf; never an unrelated host path. The caller/system manager owns delegation; Workers owns only
  // the per-launch subdirectories it creates. Call before launching.
  [[nodiscard]] bool set_delegated_cgroup_root(std::string root);
  [[nodiscard]] LaunchResult launch(DomainHandle domain, const IsolationPolicy& policy,
                                    const std::string& executable,
                                    const std::vector<std::string>& arguments);
  // Only anonymous pipes and connected AF_UNIX stream/seqpacket sockets.
  // The trusted caller owns the source and peer, including SCM_RIGHTS policy.
  [[nodiscard]] LaunchResult launch(DomainHandle domain, const IsolationPolicy& policy,
                                    const std::string& executable,
                                    const std::vector<std::string>& arguments,
                                    const LaunchOptions& options);
  [[nodiscard]] bool stop(DomainHandle domain);
  [[nodiscard]] bool has_kernel_attestation(DomainHandle domain) const;
  // Diagnostic for the last launch on this calling thread. 0 means no
  // child-reported setup errno or cgroup provisioning errno (not proof of success).
  [[nodiscard]] static int last_kernel_setup_errno();

  // Fault injection is for preflight transaction tests, not a real kernel setup.
  void fail_next_setup_after(std::size_t stages);

 private:
  [[nodiscard]] static bool known(IsolationRequirement requirement);
  [[nodiscard]] static bool valid(const IsolationPolicy& policy);
  [[nodiscard]] static bool narrows(const IsolationPolicy& parent,
                                    const IsolationPolicy& child);
  [[nodiscard]] bool respects_ancestors(DomainHandle domain,
                                        const IsolationPolicy& policy) const;

  Supervisor& supervisor_;
  std::optional<std::string> delegated_cgroup_root_;
  mutable std::mutex mutex_;
  std::vector<std::pair<DomainHandle, IsolationPolicy>> policies_;
  std::optional<std::size_t> pending_setup_failure_;
  struct ManagedChild {
    DomainHandle domain; pid_t pid; int pidfd;
    // Owned cgroup directories, outermost first; removed only after reap.
    std::vector<std::string> owned_cgroups;
  };
  std::vector<ManagedChild> children_;
};

} // namespace Workers::runtime
