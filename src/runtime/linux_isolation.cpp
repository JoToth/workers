#include <Workers/runtime/linux_isolation.hpp>
#include "cgroup_mount_mapping.hpp"
#include "isolation_launch_protocol.hpp"
#include <chrono>
#include <dlfcn.h>
#include <spawn.h>
#include <sys/mman.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <climits>
#include <csignal>
#include <cstring>
#include <atomic>
#include <fstream>
#include <filesystem>
#include <sstream>
#include <string_view>
#include <cstdio>
#include <cstdlib>
#include <cstddef>
#include <fcntl.h>
#include <new>
#include <linux/audit.h>
#include <linux/capability.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <sched.h>
#include <sys/mount.h>
#include <poll.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

namespace Workers::runtime {
namespace {

using namespace isolation_launch_detail;
thread_local int g_last_kernel_setup_errno = 0;

bool write_all(int fd, const char* data, std::size_t count) {
  while (count) {
    const auto n = ::write(fd, data, count);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) return false;
    data += n; count -= static_cast<std::size_t>(n);
  }
  return true;
}
// Snapshot borrowed descriptors before spawn. The caller must keep sources
// stable during launch; validating the duplicate avoids a check/use gap in
// the child. No temporary FD is ever published or inherited by the payload.
struct PreparedFds {
  struct Entry { int source; int target; int snapshot = -1; };
  std::vector<Entry> entries;
  ~PreparedFds() { release(); }
  void release() {
    for (auto& entry : entries) {
      if (entry.snapshot >= 0) ::close(entry.snapshot);
      entry.snapshot = -1;
    }
  }
};

bool supported_ipc_fd(int fd) {
  struct stat info{};
  const int flags = ::fcntl(fd, F_GETFL);
  if (flags < 0 || (flags & O_PATH) || ::fstat(fd, &info) != 0) return false;
  if (S_ISFIFO(info.st_mode)) {
    // Named FIFOs also report S_IFIFO. Accept only kernel anonymous pipes.
    const auto path = std::string("/proc/self/fd/") + std::to_string(fd);
    char link[128];
    const auto n = ::readlink(path.c_str(), link, sizeof(link));
    if (n <= 0 || n >= static_cast<ssize_t>(sizeof(link))) return false;
    const std::string_view name(link, static_cast<std::size_t>(n));
    return name.starts_with("pipe:[") && name.ends_with("]");
  }
  if (!S_ISSOCK(info.st_mode)) return false;
  int type = 0;
  socklen_t size = sizeof(type);
  if (::getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &size) != 0 ||
      (type != SOCK_STREAM && type != SOCK_SEQPACKET)) return false;
  sockaddr_storage peer{};
  size = sizeof(peer);
  return ::getpeername(fd, reinterpret_cast<sockaddr*>(&peer), &size) == 0 &&
      peer.ss_family == AF_UNIX;
}

// cgroup v2 controllers are configured only in a delegated writable subtree.
// A visible /sys/fs/cgroup is NOT proof of delegation. All operations fail
// closed on read-only mounts, missing controllers or failed membership writes.
namespace fs = std::filesystem;
struct CgroupProvision {
  std::vector<std::string> directories; // ancestor-to-leaf, owned by Workers
  std::string leaf;
  ~CgroupProvision() { rollback(); }
  void rollback();
};

std::atomic<std::uint64_t> g_cgroup_sequence{0};

// Coverage-only fault seam: scoped to the test thread and compiled out of
// ordinary builds. It never changes cgroup kernel enforcement in production.
#if defined(WORKERS_ISOLATION_COVERAGE_PROBES)
thread_local int g_cgroup_probe_mode = 0;
thread_local int g_cgroup_subtree_reads = 0;
#endif

bool read_cgroup_text(const fs::path& path, std::string& value) {
#if defined(WORKERS_ISOLATION_COVERAGE_PROBES)
  if (path.filename() == "cgroup.subtree_control" &&
      ++g_cgroup_subtree_reads == 2 && g_cgroup_probe_mode == 1) {
    errno = EIO;
    return false;
  }
#endif
  std::ifstream stream(path);
  if (!stream) return false;
  std::ostringstream contents;
  contents << stream.rdbuf();
  if (stream.bad()) return false;
  value = contents.str();
  return true;
}

bool write_cgroup_text(const fs::path& path, const std::string& value) {
#if defined(WORKERS_ISOLATION_COVERAGE_PROBES)
  // Regular test files do not emulate cgroupfs subtree-control side effects.
  // A no-op write lets readback verification exercise a real fail-closed path.
  if (path.filename() == "cgroup.subtree_control" && g_cgroup_probe_mode == 2)
    return true;
#endif
  const int fd = ::open(path.c_str(), O_WRONLY | O_CLOEXEC);
  if (fd < 0) return false;
  const bool ok = write_all(fd, value.data(), value.size());
  const int saved = errno;
  const bool closed = ::close(fd) == 0;
  errno = saved;
  return ok && closed;
}

bool contains_controller(const std::string& controllers, const char* name) {
  std::istringstream words(controllers);
  std::string token;
  while (words >> token) if (token == name) return true;
  return false;
}

bool ensure_cgroup_controllers(const fs::path& directory) {
  std::string available, enabled;
  if (!read_cgroup_text(directory / "cgroup.controllers", available) ||
      !read_cgroup_text(directory / "cgroup.subtree_control", enabled)) {
    if (!errno) errno = EIO;
    return false;
  }
  if (!contains_controller(available, "memory") ||
      !contains_controller(available, "pids")) {
    errno = ENODEV;
    return false;
  }
  if (contains_controller(enabled, "memory") && contains_controller(enabled, "pids"))
    return true;
  // cgroup v2 no-internal-process constraint: enabling domain controllers
  // in a populated cgroup can fail with EBUSY. Never migrate or kill the
  // caller's processes, and never modify an ancestor to evade this rule.
  std::string members;
  if (!read_cgroup_text(directory / "cgroup.procs", members)) {
    if (!errno) errno = EIO;
    return false;
  }
  if (members.find_first_not_of(" \t\r\n") != std::string::npos) {
    errno = EBUSY;
    return false;
  }
  std::string requested;
  if (!contains_controller(enabled, "memory")) requested += "+memory";
  if (!contains_controller(enabled, "pids")) requested +=
      (requested.empty() ? "" : " ") + std::string("+pids");
  if (!write_cgroup_text(directory / "cgroup.subtree_control", requested)) return false;
  if (!read_cgroup_text(directory / "cgroup.subtree_control", enabled)) {
    if (!errno) errno = EIO;
    return false;
  }
  if (!contains_controller(enabled, "memory") || !contains_controller(enabled, "pids")) {
    errno = EIO;
    return false;
  }
  return true;
}

bool set_cgroup_limits(const fs::path& directory, const IsolationPolicy& policy) {
  // A parent-only policy may supply only one limit; a missing limit stays
  // unlimited here but cannot override a kernel-enforced ancestor limit.
  const std::string memory = policy.maximum_memory_bytes ?
      std::to_string(*policy.maximum_memory_bytes) : "max";
  const std::string pids = policy.maximum_processes ?
      std::to_string(*policy.maximum_processes) : "max";
  if (!write_cgroup_text(directory / "memory.max", memory) ||
      !write_cgroup_text(directory / "pids.max", pids)) return false;
  std::string memory_readback, pids_readback;
  return read_cgroup_text(directory / "memory.max", memory_readback) &&
         read_cgroup_text(directory / "pids.max", pids_readback) &&
         memory_readback.starts_with(memory + "\n") &&
         pids_readback.starts_with(pids + "\n");
}

#if defined(WORKERS_ISOLATION_COVERAGE_PROBES)
// Preserve historical parser contracts using a deterministic conventional view.
bool parse_cgroup_root(std::istream& membership, fs::path& root) {
  std::string hierarchy;
  if (detail::unified_membership(membership, hierarchy)) return false;
  root = fs::path(detail::translate_cgroup_path("/", "/sys/fs/cgroup", hierarchy));
  if (hierarchy == "/") root /= "";
  return true;
}
#endif

bool current_cgroup_root(fs::path& root, std::string* hierarchy = nullptr) {
#if defined(WORKERS_ISOLATION_COVERAGE_PROBES)
  // Deterministic missing /proc/self/cgroup simulation; coverage builds only.
  if (g_cgroup_probe_mode == 3) { errno = ENOENT; return false; }
#endif
  detail::CgroupLocation location;
  if (int error = detail::current_cgroup_location(location)) { errno = error; return false; }
  root = location.path;
  if (hierarchy) *hierarchy = std::move(location.hierarchy);
  return true;
}

// Accept either an explicit descendant of the caller's cgroup (legacy) or
// its immediately enclosing delegated manager cgroup. The latter is required
// by cgroup v2's no-internal-process rule: the caller resides in a runner
// leaf while Workers creates sibling resource-limited leaves. Never choose
// an unrelated ancestor, move host processes, or trust a path by name alone.
bool check_delegated_controllers(const fs::path& selected) {
  std::string controllers;
  if (!read_cgroup_text(selected / "cgroup.controllers", controllers)) {
    if (!errno) errno = EINVAL;
    return false;
  }
  return true;
}

bool validate_delegated_root(const fs::path& requested, fs::path& verified) {
  fs::path membership;
  std::string member_hierarchy;
  if (requested.native().find('\0') != std::string::npos ||
      !current_cgroup_root(membership, &member_hierarchy) || !requested.is_absolute()) {
    errno = EINVAL;
    return false;
  }
  std::error_code ec;
  (void)fs::canonical(membership, ec);
  if (ec) { errno = ec.value(); return false; }
  const auto selected = fs::canonical(requested, ec);
  if (ec) { errno = ec.value(); return false; }
  std::string selected_hierarchy;
  if (!detail::selected_cgroup_hierarchy(selected.native(), selected_hierarchy)) {
    errno = EPERM;
    return false;
  }
  const bool own_subtree = detail::path_contains(member_hierarchy, selected_hierarchy);
  const bool delegated_parent = selected_hierarchy != "/" &&
      fs::path(selected_hierarchy) == fs::path(member_hierarchy).parent_path();
  if (!own_subtree && !delegated_parent) {
    errno = EPERM;
    return false;
  }
  // A cgroupfs control file is not an authorization token: the manager must
  // have delegated ownership of the selected directory to this uid.
  struct stat details{};
  if (::stat(selected.c_str(), &details) != 0) return false;
  if (details.st_uid != ::geteuid()) { errno = EPERM; return false; }
  if (!check_delegated_controllers(selected)) return false;
  verified = selected;
  return true;
}

// Each launch gets its own hierarchy; ancestor limits are installed as real
// parent cgroups, not merely copied as logical policy values.
bool provision_cgroups(const std::vector<IsolationPolicy>& ancestors,
                       const IsolationPolicy& policy, CgroupProvision& provision,
                       const std::optional<std::string>& delegated_root) {
  fs::path directory;
  if (delegated_root) {
    if (!validate_delegated_root(*delegated_root, directory)) return false;
  } else if (!current_cgroup_root(directory)) {
    errno = ENOENT;
    return false;
  }
  if (!ensure_cgroup_controllers(directory)) return false;
  const auto id = g_cgroup_sequence.fetch_add(1, std::memory_order_relaxed);
  const std::string basename = "workers-" + std::to_string(::getpid()) + "-" + std::to_string(id);
  for (std::size_t level = 0; level <= ancestors.size(); ++level) {
    directory /= basename + "-" + std::to_string(level);
    if (::mkdir(directory.c_str(), 0700) != 0) return false;
    provision.directories.push_back(directory.string());
    const auto& applied = level == ancestors.size() ? policy : ancestors[level];
    if (!set_cgroup_limits(directory, applied)) return false;
    if (level != ancestors.size() && !ensure_cgroup_controllers(directory)) return false;
  }
  provision.leaf = directory.string();
  return true;
}

bool assign_cgroup_child(const CgroupProvision& provision, pid_t pid) {
  const std::string id = std::to_string(pid);
  if (!write_cgroup_text(fs::path(provision.leaf) / "cgroup.procs", id)) return false;
  // Membership must be acknowledged by the kernel, not merely a successful
  // write() to a pseudo-file.
  std::string members;
  if (!read_cgroup_text(fs::path(provision.leaf) / "cgroup.procs", members)) return false;
  std::istringstream lines(members);
  pid_t member = -1;
  while (lines >> member) if (member == pid) return true;
  return false;
}

bool remove_owned_cgroups(const std::vector<std::string>& directories) {
  // Even after waitpid(), cgroup process-state release can lag behind reap.
  // Retry boundedly; never report successful cleanup while a directory exists.
  for (auto it = directories.rbegin(); it != directories.rend(); ++it) {
    bool removed = false;
    for (int attempt = 0; attempt != 100; ++attempt) {
      if (::rmdir(it->c_str()) == 0 || errno == ENOENT) {
        removed = true;
        break;
      }
      if (errno != EBUSY && errno != ENOTEMPTY) break;
      timespec delay{0, 1000000}; // 1 ms, bounded to 100 ms per directory
      (void)::nanosleep(&delay, nullptr);
    }
    if (!removed) return false;
  }
  return true;
}

#if defined(WORKERS_ISOLATION_COVERAGE_PROBES)
// Compare exact parsed path (or refusal) using the production parser. This
// entry point is compiled out of normal builds.
extern "C" __attribute__((visibility("default"))) int workers_isolation_membership_coverage_probe(
    const char* membership, const char* expected) {
  std::istringstream input(membership);
  fs::path root;
  const bool accepted = parse_cgroup_root(input, root);
  return expected ? !(accepted && root.native() == expected) : accepted;
}

// Each scenario returns a boolean result; the caller asserts fail-closed
// behavior and errno. This API exists only in coverage-instrumented builds.
extern "C" __attribute__((visibility("default"))) int workers_isolation_coverage_probe(
    int scenario, const char* directory) {
  const fs::path path(directory);
  errno = 0;
  g_cgroup_probe_mode = 0;
  g_cgroup_subtree_reads = 0;
  if (scenario == 1 || scenario == 2 || scenario == 3 ||
      scenario == 4 || scenario == 5 || scenario == 6) {
    if (scenario == 5) g_cgroup_probe_mode = 1;
    if (scenario == 6) g_cgroup_probe_mode = 2;
    const bool ok = ensure_cgroup_controllers(path);
    g_cgroup_probe_mode = 0;
    return ok ? 1 : 0;
  }
  if (scenario == 7) {
    std::istringstream input("1::/user.slice\n0::/../../etc\n");
    fs::path root;
    return parse_cgroup_root(input, root) ? 1 : 0;
  }
  if (scenario == 8) {
    std::istringstream input("1::/user.slice\n");
    fs::path root;
    return parse_cgroup_root(input, root) ? 1 : 0;
  }
  if (scenario == 9) {
    CgroupProvision provision;
    provision.leaf = directory;
    return assign_cgroup_child(provision, ::getpid()) ? 1 : 0;
  }
  if (scenario == 10) {
    return remove_owned_cgroups({directory}) ? 1 : 0;
  }
  if (scenario == 11) {
    CgroupProvision provision;
    provision.leaf = directory;
    return assign_cgroup_child(provision, ::getpid()) ? 1 : 0;
  }
  if (scenario == 12) return check_delegated_controllers(path) ? 1 : 0;
  if (scenario == 13) {
    CgroupProvision provision;
    g_cgroup_probe_mode = 3;
    const bool result = provision_cgroups({}, IsolationPolicy{}, provision, std::nullopt);
    g_cgroup_probe_mode = 0;
    return result ? 1 : 0;
  }
  return -1;
}
#endif

void CgroupProvision::rollback() {
  (void)remove_owned_cgroups(directories);
  directories.clear();
}

// Reading EOF after exec is the only successful setup response.
// A failure sends its errno; failures in a PID-namespace wrapper are also
// forwarded to the original parent.
// Resolve only beside the loaded DSO; no PATH or environment override.
std::string launcher_path() {
  Dl_info info{};
  if (!::dladdr(reinterpret_cast<const void*>(&launcher_path), &info) || !info.dli_fname) return {};
  if (!fs::path(info.dli_fname).is_absolute()) return {};
  std::error_code error;
  const auto library = fs::canonical(info.dli_fname, error);
  if (error) return {};
  return (library.parent_path() / WORKERS_ISOLATION_LAUNCHER_NAME).string();
}
struct OwnedFd {
  int fd = -1;
  ~OwnedFd() { close(); }
  void close() { if (fd >= 0) ::close(fd); fd = -1; }
};
struct Channel {
  int fd[2]{-1, -1};
  ~Channel() { close(0); close(1); }
  bool open() { return ::socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, fd) == 0; }
  void close(int index) { if (fd[index] >= 0) ::close(fd[index]); fd[index] = -1; }
};
struct SpawnActions {
  posix_spawn_file_actions_t actions;
  bool initialized = false;
  ~SpawnActions() { if (initialized) ::posix_spawn_file_actions_destroy(&actions); }
};
struct SpawnAttributes {
  posix_spawnattr_t attributes;
  bool initialized = false;
  ~SpawnAttributes() { if (initialized) ::posix_spawnattr_destroy(&attributes); }
};
int spawn_launcher(const std::string& path, const PreparedFds& prepared,
                   Channel& channel, Channel& gate, const OwnedFd& config, pid_t& pid) {
  SpawnActions actions;
  SpawnAttributes attributes;
  int error = ::posix_spawn_file_actions_init(&actions.actions);
  if (error) return error;
  actions.initialized = true;
  error = ::posix_spawnattr_init(&attributes.attributes);
  if (error) return error;
  attributes.initialized = true;
  const int floor = first_ipc_slot + static_cast<int>(prepared.entries.size());
  OwnedFd status, release, data;
  status.fd = ::fcntl(channel.fd[1], F_DUPFD_CLOEXEC, floor);
  if (status.fd < 0) return errno;
  release.fd = ::fcntl(gate.fd[1], F_DUPFD_CLOEXEC, floor);
  if (release.fd < 0) return errno;
  data.fd = ::fcntl(config.fd, F_DUPFD_CLOEXEC, floor);
  if (data.fd < 0) return errno;
  for (int fd : {channel.fd[0], channel.fd[1], gate.fd[0], gate.fd[1], config.fd}) {
    if (fd >= 0 && fd < 3 && (error = ::posix_spawn_file_actions_addclose(&actions.actions, fd))) return error;
  }
  for (const auto& [source, target] : {std::pair{status.fd, status_slot},
       std::pair{release.fd, gate_slot}, std::pair{data.fd, config_slot}}) {
    if ((error = ::posix_spawn_file_actions_adddup2(&actions.actions, source, target))) return error;
  }
  for (std::size_t i = 0; i < prepared.entries.size(); ++i) {
    if ((error = ::posix_spawn_file_actions_adddup2(&actions.actions, prepared.entries[i].snapshot,
                                                  first_ipc_slot + static_cast<int>(i)))) return error;
  }
  if ((error = ::posix_spawn_file_actions_addclosefrom_np(&actions.actions, floor))) return error;
  sigset_t defaults, mask;
  ::sigfillset(&defaults); ::sigemptyset(&mask);
  if ((error = ::posix_spawnattr_setsigdefault(&attributes.attributes, &defaults)) ||
      (error = ::posix_spawnattr_setsigmask(&attributes.attributes, &mask)) ||
      (error = ::posix_spawnattr_setpgroup(&attributes.attributes, 0)) ||
      (error = ::posix_spawnattr_setflags(&attributes.attributes,
                 POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETPGROUP))) return error;
  char* argv[]{const_cast<char*>(path.c_str()), nullptr};
  char* env[]{nullptr};
  return ::posix_spawn(&pid, path.c_str(), &actions.actions, &attributes.attributes, argv, env);
}
int await_exec(int fd, std::chrono::steady_clock::time_point deadline) {
  bool ready = false;
  for (;;) {
    const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
    if (remaining.count() <= 0) return ETIMEDOUT;
    pollfd poller{fd, POLLIN, 0};
    const int polled = ::poll(&poller, 1, static_cast<int>(remaining.count()));
    if (polled < 0 && errno == EINTR) continue;
    if (polled == 0) return ETIMEDOUT;
    if (polled < 0) return errno;
    SetupError report{};
    const auto n = ::recv(fd, &report, sizeof(report), MSG_TRUNC | MSG_DONTWAIT);
    if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
    if (n == 0) return ready ? 0 : EIO;
    if (n != sizeof(report)) return EIO;
    if (report.code != 0) return report.code;
    if (ready) return EIO;
    ready = true;
  }
}
bool unsupported_errno(int error) {
  return error == EPERM || error == EACCES || error == EOPNOTSUPP ||
         error == ENOSYS || error == EINVAL;
}

void terminate_child(pid_t pid, int pidfd) {
  // Each isolated child is its own process group (including PID-NS wrappers).
  siginfo_t info{};
  if (pidfd >= 0 && ::waitid(P_PIDFD, static_cast<id_t>(pidfd), &info,
                             WEXITED | WNOWAIT | WNOHANG) < 0 && errno == ECHILD) {
    ::close(pidfd);
    return;
  }
  (void)::kill(-pid, SIGKILL);
  (void)::kill(pid, SIGKILL);
  int status = 0;
  while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
  if (pidfd >= 0) ::close(pidfd);
}

struct ChildGuard {
  pid_t pid;
  int pidfd = -1;
  ~ChildGuard() { if (pid > 0) terminate_child(pid, pidfd); }
  void release() { pid = -1; pidfd = -1; }
};

} // namespace

bool LinuxIsolation::known(IsolationRequirement requirement) {
  switch (requirement) {
    case IsolationRequirement::user_namespace:
    case IsolationRequirement::mount_namespace:
    case IsolationRequirement::pid_namespace:
    case IsolationRequirement::network_namespace:
    case IsolationRequirement::seccomp_filter:
    case IsolationRequirement::close_inherited_fds:
    case IsolationRequirement::close_unlisted_fds:
    case IsolationRequirement::cgroup_v2:
      return true;
  }
  return false;
}

bool LinuxIsolation::valid(const IsolationPolicy& policy) {
  return std::all_of(policy.mandatory.begin(), policy.mandatory.end(), known) &&
         std::all_of(policy.allowed_ipc_fds.begin(), policy.allowed_ipc_fds.end(),
                     [](int fd) { return fd >= 3 && fd < INT_MAX; }) &&
         (policy.allowed_ipc_fds.empty() || policy.mandatory.contains(IsolationRequirement::close_unlisted_fds)) &&
         !(policy.mandatory.contains(IsolationRequirement::close_unlisted_fds) &&
           policy.mandatory.contains(IsolationRequirement::close_inherited_fds)) &&
         (!policy.maximum_processes || *policy.maximum_processes != 0) &&
         (!policy.maximum_memory_bytes || *policy.maximum_memory_bytes != 0) &&
         (!policy.syscall_denial || (policy.mandatory.contains(IsolationRequirement::seccomp_filter) &&
                                    policy.syscall_denial->first >= 0 && policy.syscall_denial->second > 0 &&
                                    policy.syscall_denial->second <= 4095)) &&
         std::none_of(policy.forbidden_host_paths.begin(), policy.forbidden_host_paths.end(),
                      [](const std::string& path) { return path.empty() || path[0] != '/' || path.find('\0') != std::string::npos; }) &&
         (!policy.private_root_enabled || policy.mandatory.contains(IsolationRequirement::mount_namespace)) &&
         (!policy.private_root_source || (policy.private_root_enabled &&
            policy.private_root_source->size() > 1 &&
            policy.private_root_source->front() == '/' &&
            policy.private_root_source->find('\0') == std::string::npos &&
            policy.mandatory.contains(IsolationRequirement::mount_namespace))) &&
         (!policy.network_egress_denied || policy.mandatory.contains(IsolationRequirement::network_namespace)) &&
         (policy.forbidden_host_paths.empty() || policy.mandatory.contains(IsolationRequirement::mount_namespace)) &&
         ((!policy.maximum_processes && !policy.maximum_memory_bytes) ||
          policy.mandatory.contains(IsolationRequirement::cgroup_v2));
}

bool LinuxIsolation::narrows(const IsolationPolicy& parent, const IsolationPolicy& child) {
  const auto subset = [](const auto& required, const auto& candidate) {
    return std::includes(candidate.begin(), candidate.end(), required.begin(), required.end());
  };
  const auto bounded = [](const auto& ancestor, const auto& descendant) {
    return !ancestor || (descendant && *descendant <= *ancestor);
  };
  const bool preserves_requirements = std::all_of(parent.mandatory.begin(), parent.mandatory.end(),
      [&](IsolationRequirement requirement) {
        return child.mandatory.contains(requirement) ||
            (requirement == IsolationRequirement::close_unlisted_fds &&
             child.mandatory.contains(IsolationRequirement::close_inherited_fds));
      });
  return preserves_requirements && subset(child.allowed_ipc_fds, parent.allowed_ipc_fds) &&
         subset(parent.forbidden_host_paths, child.forbidden_host_paths) &&
         (!parent.network_egress_denied || child.network_egress_denied) &&
         (!parent.syscall_denial || parent.syscall_denial == child.syscall_denial) &&
         (!parent.private_root_enabled || child.private_root_enabled) &&
         (!parent.private_root_source || parent.private_root_source == child.private_root_source) &&
         bounded(parent.maximum_processes, child.maximum_processes) &&
         bounded(parent.maximum_memory_bytes, child.maximum_memory_bytes);
}

bool LinuxIsolation::respects_ancestors(DomainHandle domain, const IsolationPolicy& policy) const {
  for (const auto& [ancestor, inherited] : policies_) {
    // A registered policy constrains its owner as well as descendants.
    if (supervisor_.tree_.is_live(ancestor) &&
        (ancestor == domain || supervisor_.tree_.is_ancestor(ancestor, domain)) &&
        !narrows(inherited, policy)) return false;
  }
  return true;
}

bool LinuxIsolation::kernel_interface_visible(IsolationRequirement requirement) const {
  const char* marker = nullptr;
  switch (requirement) {
    case IsolationRequirement::user_namespace: marker = "/proc/self/ns/user"; break;
    case IsolationRequirement::mount_namespace: marker = "/proc/self/ns/mnt"; break;
    case IsolationRequirement::pid_namespace: marker = "/proc/self/ns/pid"; break;
    case IsolationRequirement::network_namespace: marker = "/proc/self/ns/net"; break;
    case IsolationRequirement::seccomp_filter: marker = "/proc/self/status"; break;
    case IsolationRequirement::close_inherited_fds:
    case IsolationRequirement::close_unlisted_fds: marker = "/proc/self/fd"; break;
    case IsolationRequirement::cgroup_v2: return detail::cgroup_interface_visible();
  }
  if (!marker) return false;
  struct stat info {};
  return ::stat(marker, &info) == 0;
}

FeatureAvailability LinuxIsolation::probe(IsolationRequirement requirement) const {
  // Feature availability is an operational result, not /proc existence.
  // Full per-feature setup probes are intentionally separate from launch.
  (void)requirement;
  return FeatureAvailability::unavailable;
}

PolicyDecision LinuxIsolation::validate(DomainHandle parent, DomainHandle child,
                                        const IsolationPolicy& policy) const {
  std::lock_guard guard(mutex_);
  std::lock_guard supervisor_guard(supervisor_.mutex_);
  const auto* p = supervisor_.domain_record(parent);
  const auto* c = supervisor_.domain_record(child);
  if (!p || !c || p->state != DomainLifecycleState::running ||
      c->state != DomainLifecycleState::running ||
      !supervisor_.tree_.is_live(parent) || !supervisor_.tree_.is_live(child) ||
      !(parent == child || supervisor_.tree_.is_ancestor(parent, child)) || !valid(policy) ||
      !respects_ancestors(child, policy)) return PolicyDecision::denied;
  return PolicyDecision::allowed;
}

bool LinuxIsolation::set_delegated_cgroup_root(std::string root) {
  std::lock_guard guard(mutex_);
  if (!children_.empty()) return false;
  fs::path verified;
  if (!validate_delegated_root(root, verified)) return false;
  delegated_cgroup_root_ = verified.string();
  return true;
}

bool LinuxIsolation::set_policy(DomainHandle domain, const IsolationPolicy& policy) {
  std::lock_guard guard(mutex_);
  std::lock_guard supervisor_guard(supervisor_.mutex_);
  const auto* d = supervisor_.domain_record(domain);
  if (!d || d->state != DomainLifecycleState::running ||
      !supervisor_.tree_.is_live(domain) || !valid(policy) ||
      !respects_ancestors(domain, policy)) return false;
  // Never silently tighten the policy above an already-running child: the
  // kernel will not retroactively install that extra protection in its image.
  if (std::any_of(children_.begin(), children_.end(), [&](const ManagedChild& child) {
      return child.domain == domain || supervisor_.tree_.is_ancestor(domain, child.domain);
    })) return false;
  const auto entry = std::find_if(policies_.begin(), policies_.end(),
                                  [&](const auto& record) { return record.first == domain; });
  if (entry != policies_.end()) {
    // respects_ancestors already checked the existing policy of this domain.
    entry->second = policy;
  } else {
    policies_.emplace_back(domain, policy);
  }
  return true;
}

LinuxIsolation::~LinuxIsolation() {
  std::lock_guard guard(mutex_);
  for (const auto& child : children_) {
    terminate_child(child.pid, child.pidfd);
    remove_owned_cgroups(child.owned_cgroups);
  }
}

LaunchResult LinuxIsolation::launch(DomainHandle domain, const IsolationPolicy& policy,
                                    const std::string& executable,
                                    const std::vector<std::string>& arguments) {
  return launch(domain, policy, executable, arguments, {});
}

LaunchResult LinuxIsolation::launch(DomainHandle domain, const IsolationPolicy& policy,
                                    const std::string& executable,
                                    const std::vector<std::string>& arguments,
                                    const LaunchOptions& options) {
  g_last_kernel_setup_errno = 0;
  std::lock_guard guard(mutex_);
  std::lock_guard supervisor_guard(supervisor_.mutex_);
  const auto* d = supervisor_.domain_record(domain);
  if (!d || d->state != DomainLifecycleState::running ||
      !supervisor_.tree_.is_live(domain) || !valid(policy) ||
      !respects_ancestors(domain, policy) ||
      executable.find('\0') != std::string::npos ||
      std::any_of(arguments.begin(), arguments.end(),
                  [](const std::string& arg) { return arg.find('\0') != std::string::npos; }))
    return {LaunchStatus::denied, std::nullopt, {}};
  const std::size_t fault_stage = pending_setup_failure_.value_or(0);
  pending_setup_failure_.reset();
  if (fault_stage == 1) {
    return {LaunchStatus::setup_failed, std::nullopt, {}};
  }
  if (std::any_of(children_.begin(), children_.end(),
                  [&](const ManagedChild& child) { return child.domain == domain; }))
    return {LaunchStatus::denied, std::nullopt, {}};
  // Never attest an empty policy, a missing executable, or cgroup without real limits.
  if (policy.mandatory.empty() || executable.empty() ||
      policy.private_root_source || // custom image roots are not yet supported
      (policy.mandatory.contains(IsolationRequirement::cgroup_v2) &&
       !policy.maximum_memory_bytes && !policy.maximum_processes))
    return {LaunchStatus::unsupported, std::nullopt, {}};
  struct sigaction disposition{};
  if (::sigaction(SIGCHLD, nullptr, &disposition) != 0 ||
      disposition.sa_handler == SIG_IGN || (disposition.sa_flags & SA_NOCLDWAIT))
    return {LaunchStatus::denied, std::nullopt, {}};
  const auto path = launcher_path();
  if (path.empty()) return {LaunchStatus::setup_failed, std::nullopt, {}};
  if (options.inherited_fds.size() > max_mappings) return {LaunchStatus::denied, std::nullopt, {}};
  PreparedFds prepared;
  prepared.entries.reserve(options.inherited_fds.size());
  int highest = first_ipc_slot + static_cast<int>(options.inherited_fds.size());
  for (const auto& mapping : options.inherited_fds) {
    if (mapping.source < 0 || mapping.source == INT_MAX ||
        !policy.allowed_ipc_fds.contains(mapping.target))
      return {LaunchStatus::denied, std::nullopt, {}};
    highest = std::max({highest, mapping.source, mapping.target});
    prepared.entries.push_back({mapping.source, mapping.target});
  }
  std::sort(prepared.entries.begin(), prepared.entries.end(),
            [](const auto& a, const auto& b) { return a.target < b.target; });
  if (std::adjacent_find(prepared.entries.begin(), prepared.entries.end(),
          [](const auto& a, const auto& b) { return a.target == b.target; }) != prepared.entries.end())
    return {LaunchStatus::denied, std::nullopt, {}};
  std::vector<int> mapped;
  mapped.reserve(prepared.entries.size());
  for (auto& entry : prepared.entries) {
    entry.snapshot = ::fcntl(entry.source, F_DUPFD_CLOEXEC, highest + 1);
    if (entry.snapshot < 0) {
      g_last_kernel_setup_errno = errno;
      return {LaunchStatus::setup_failed, std::nullopt, {}};
    }
    if (!supported_ipc_fd(entry.snapshot)) return {LaunchStatus::denied, std::nullopt, {}};
    mapped.push_back(entry.target);
  }
  auto verified = policy.mandatory;
  verified.insert(mapped.empty() ? IsolationRequirement::close_inherited_fds :
                                  IsolationRequirement::close_unlisted_fds);
  // Parent handles children only after the child has installed all enforcement
  // and the kernel has accepted exec. No handle escapes on partial failure.
  // Provision the complete kernel hierarchy before spawning. A cgroup
  // request must never silently degrade to an unconfined child.
  CgroupProvision cgroup;
  const bool requires_cgroup = policy.mandatory.contains(IsolationRequirement::cgroup_v2);
  if (requires_cgroup) {
    std::vector<IsolationPolicy> ancestors;
    // Walk the actual domain tree, rather than relying on policy insertion
    // order, so OS nesting always matches the supervisor ancestry.
    for (auto current = supervisor_.tree_.parent(domain); current;
         current = supervisor_.tree_.parent(*current)) {
      const auto inherited = std::find_if(policies_.begin(), policies_.end(),
          [&](const auto& entry) { return entry.first == *current; });
      if (inherited != policies_.end() &&
          inherited->second.mandatory.contains(IsolationRequirement::cgroup_v2))
        ancestors.push_back(inherited->second);
    }
    std::reverse(ancestors.begin(), ancestors.end());
    if (!provision_cgroups(ancestors, policy, cgroup, delegated_cgroup_root_)) {
      g_last_kernel_setup_errno = errno ? errno : EIO;
      return {LaunchStatus::unsupported, std::nullopt, {}};
    }
  }
  Config config;
  config.policy = policy;
  config.fault_stage = fault_stage;
  config.targets = mapped;
  config.arguments.push_back(executable);
  config.arguments.insert(config.arguments.end(), arguments.begin(), arguments.end());
  // Caller must not mutate the process environment concurrently.
  for (char** entry = environ; entry && *entry; ++entry) config.environment.emplace_back(*entry);
  auto encoded = encode(config);
  if (!encoded.ok) return {LaunchStatus::denied, std::nullopt, {}};
  OwnedFd data;
  data.fd = ::memfd_create("workers-isolation-config", MFD_CLOEXEC | MFD_ALLOW_SEALING);
  if (data.fd < 0 || !write_all(data.fd, encoded.bytes.data(), encoded.bytes.size()) ||
      ::lseek(data.fd, 0, SEEK_SET) < 0 ||
      ::fcntl(data.fd, F_ADD_SEALS, F_SEAL_WRITE | F_SEAL_GROW | F_SEAL_SHRINK | F_SEAL_SEAL) != 0) {
    g_last_kernel_setup_errno = errno ? errno : EIO;
    return {LaunchStatus::setup_failed, std::nullopt, {}};
  }
  Channel gate, channel;
#if defined(WORKERS_ISOLATION_COVERAGE_PROBES)
  const bool fail_gate_socketpair = requires_cgroup && fault_stage == 24;
#else
  const bool fail_gate_socketpair = false;
#endif
  if (fail_gate_socketpair || !gate.open() || fault_stage == 2 || !channel.open())
    return {LaunchStatus::setup_failed, std::nullopt, {}};
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  pid_t pid = -1;
  const int spawn_error = fault_stage == 3 ? EAGAIN : spawn_launcher(path, prepared, channel, gate, data, pid);
  if (spawn_error) {
    g_last_kernel_setup_errno = spawn_error;
    return {LaunchStatus::setup_failed, std::nullopt, {}};
  }
  ChildGuard child_guard{pid};
  prepared.release();
  data.close(); gate.close(1); channel.close(1);
#ifdef SYS_pidfd_open
  const int pidfd = fault_stage == 4 ? -1 : static_cast<int>(::syscall(SYS_pidfd_open, pid, 0));
#else
  const int pidfd = -1;
#endif
  child_guard.pidfd = pidfd;
  if (pidfd < 0) {
    g_last_kernel_setup_errno = errno ? errno : EIO;
    return {LaunchStatus::unsupported, std::nullopt, {}};
  }
  bool assigned = false;
  try { assigned = !requires_cgroup || assign_cgroup_child(cgroup, pid); }
  catch (const std::bad_alloc&) { return {LaunchStatus::setup_failed, std::nullopt, {}}; }
#if defined(WORKERS_ISOLATION_COVERAGE_PROBES)
  const bool fail_gate_release = requires_cgroup && fault_stage == 25;
#else
  const bool fail_gate_release = false;
#endif
  const char token = 'G';
  const bool released = assigned && !fail_gate_release &&
      std::chrono::steady_clock::now() < deadline &&
      ::send(gate.fd[0], &token, 1, MSG_NOSIGNAL | MSG_DONTWAIT) == 1;
  gate.close(0);
  if (!released) {
    g_last_kernel_setup_errno = fail_gate_release ? EIO : (errno ? errno : EIO);
    return {assigned ? LaunchStatus::setup_failed : LaunchStatus::unsupported, std::nullopt, {}};
  }
  const int setup = await_exec(channel.fd[0], deadline);
  channel.close(0);
  if (setup) {
    g_last_kernel_setup_errno = setup;
    // Give a reporting helper a bounded opportunity to finish its own cleanup
    // (including coverage flush). A stuck helper is still killed and reaped.
    if (setup != ETIMEDOUT) {
      const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
      if (remaining.count() > 0) {
        pollfd exiting{pidfd, POLLIN, 0};
        (void)::poll(&exiting, 1, static_cast<int>(remaining.count()));
      }
    }
    return {unsupported_errno(setup) ? LaunchStatus::unsupported : LaunchStatus::setup_failed,
            std::nullopt, {}};
  }
  if (pidfd >= 0) {
    // An unexpected EOF is not sufficient exec evidence: a seccomp rule
    // might also prevent the error reporter's sendto() syscall. A promptly
    // exiting setup child with our reserved status (127/128), or a signal,
    // must never be advertised as an enforced running image.
    pollfd poller{pidfd, POLLIN, 0};
    if (::poll(&poller, 1, 20) > 0 && (poller.revents & POLLIN)) {
      siginfo_t exit_info{};
      if (::waitid(P_PIDFD, static_cast<id_t>(pidfd), &exit_info,
                   WEXITED | WNOWAIT | WNOHANG) != 0 ||
          exit_info.si_code != CLD_EXITED || exit_info.si_status == 127 ||
          exit_info.si_status == 128) {
            return {LaunchStatus::setup_failed, std::nullopt, {}};
      }
    }
  }
  try {
    if (fault_stage == 9) throw std::bad_alloc{};
    // Retain RAII ownership until insertion finishes: an allocation failure
    // must not orphan the kernel cgroup hierarchy.
    children_.push_back({domain, pid, pidfd, cgroup.directories});
    cgroup.directories.clear();
    child_guard.release();
  } catch (const std::bad_alloc&) {
    return {LaunchStatus::setup_failed, std::nullopt, {}};
  }
  return {LaunchStatus::enforced, pid, std::move(verified), std::move(mapped)};
}

bool LinuxIsolation::stop(DomainHandle domain) {
  std::lock_guard guard(mutex_);
  const auto child = std::find_if(children_.begin(), children_.end(),
                                  [&](const ManagedChild& record) { return record.domain == domain; });
  if (child == children_.end()) return false;
  terminate_child(child->pid, child->pidfd);
  const bool cleaned = remove_owned_cgroups(child->owned_cgroups);
  children_.erase(child);
  return cleaned;
}

int LinuxIsolation::last_kernel_setup_errno() { return g_last_kernel_setup_errno; }

bool LinuxIsolation::has_kernel_attestation(DomainHandle domain) const {
  std::lock_guard guard(mutex_);
  std::lock_guard supervisor_guard(supervisor_.mutex_);
  const auto* d = supervisor_.domain_record(domain);
  if (!d || d->state != DomainLifecycleState::running) return false;
  return std::any_of(children_.begin(), children_.end(), [&](const ManagedChild& child) {
    if (child.domain != domain) return false;
    pollfd poller{child.pidfd, POLLIN, 0};
    return ::poll(&poller, 1, 0) == 0; // kernel reports exit without reaping
  });
}

void LinuxIsolation::fail_next_setup_after(std::size_t stages) {
  std::lock_guard guard(mutex_);
  pending_setup_failure_ = stages;
}

} // namespace Workers::runtime

