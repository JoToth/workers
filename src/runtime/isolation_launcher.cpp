#include <Workers/runtime/linux_isolation.hpp>
#include "isolation_launch_protocol.hpp"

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

#if defined(WORKERS_GCOV_CHILD_FLUSH)
#include "workers_gcov_child_config.hpp"
#endif

// Only coverage builds flush child counters before exec/_exit. A strong
// reference ensures libgcov is actually linked into the shared Workers DSO;
// a weak reference can silently remain unresolved and lose all forked-child
// execution counts. Production/sanitizer builds do not invoke gcov at all.
#if defined(WORKERS_GCOV_CHILD_FLUSH)
extern "C" void __gcov_dump();
// Used only by the forked coverage child; never inherited by exec payloads.
static int child_gcov_rootfd = -1;
static bool child_gcov_private_root = false;
static void flush_child_coverage(bool emit_profile = true) {
  if (child_gcov_private_root && child_gcov_rootfd >= 0) {
    // GCOV_PREFIX=. is relative to CWD. In pre-exec trusted setup, temporarily
    // select the preopened build directory, flush, then return to the kernel-
    // confined root with an absolute chdir. O_CLOEXEC prevents payload access.
    if (::fchdir(child_gcov_rootfd) == 0) {
      if (emit_profile) __gcov_dump();
      // This child flushes exactly once before exec/_exit. A reset here would
      // execute after the final dump and never be recorded in its .gcda.
      (void)::chdir("/");
      return;
    }
  }
  if (emit_profile) __gcov_dump();
}
#else
static void flush_child_coverage(bool = true) {}
#endif

namespace Workers::runtime {
namespace {
using namespace isolation_launch_detail;
#if defined(WORKERS_GCOV_CHILD_FLUSH)
// Pivoting to a private root would otherwise make the original .gcda paths
// unreachable. A directory FD provides setup-only access to the build tree.
// GCOV_PREFIX resolves it through private /proc/self/fd; O_CLOEXEC ensures
// NO host build-tree capability crosses the exec boundary into the payload.
int configure_child_gcov(bool private_root, std::size_t fault_stage) {
  const int rootfd = ::open(WORKERS_GCOV_OUTPUT_ROOT, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (rootfd < 0) return -1;
  char prefix[64];
  // rootfd is a nonnegative int; its decimal form plus the fixed prefix
  // always fits in 64 bytes. snprintf cannot overflow this buffer.
  if (!private_root) (void)::snprintf(prefix, sizeof(prefix), "/proc/self/fd/%d", rootfd);
  // Deterministic allocation-failure probes exercise the cleanup without
  // depending on the host running out of memory during its coverage run.
  if (fault_stage == 22 || ::setenv("GCOV_PREFIX", private_root ? "." : prefix, 1) != 0 ||
      fault_stage == 23 || ::setenv("GCOV_PREFIX_STRIP", WORKERS_GCOV_PREFIX_STRIP, 1) != 0) {
    ::close(rootfd);
    return -1;
  }
  child_gcov_rootfd = rootfd;
  child_gcov_private_root = private_root;
  return rootfd;
}
#endif

bool write_all(int fd, const char* data, std::size_t count) {
  while (count) {
    const ssize_t result = ::write(fd, data, count);
    if (result < 0 && errno == EINTR) continue;
    if (result <= 0) return false;
    data += result;
    count -= static_cast<std::size_t>(result);
  }
  return true;
}

bool write_proc_file(const char* name, const char* data) {
  const int fd = ::open(name, O_WRONLY | O_CLOEXEC);
  if (fd < 0) return false;
  const bool ok = write_all(fd, data, std::strlen(data));
  ::close(fd);
  return ok;
}

int setup_user_namespace(uid_t uid, gid_t gid) {
  if (::unshare(CLONE_NEWUSER) != 0) return errno;
  (void)write_proc_file("/proc/self/setgroups", "deny");
  char mapping[96];
  int n = ::snprintf(mapping, sizeof(mapping), "0 %u 1\n", static_cast<unsigned>(uid));
  if (n < 0 || n >= static_cast<int>(sizeof(mapping)) ||
      !write_proc_file("/proc/self/uid_map", mapping)) return errno ? errno : EINVAL;
  n = ::snprintf(mapping, sizeof(mapping), "0 %u 1\n", static_cast<unsigned>(gid));
  if (n < 0 || n >= static_cast<int>(sizeof(mapping)) ||
      !write_proc_file("/proc/self/gid_map", mapping)) return errno ? errno : EINVAL;
  if (::setresgid(0, 0, 0) != 0 || ::setresuid(0, 0, 0) != 0) return errno;
  return 0;
}

int setup_namespaces(const IsolationPolicy& p, uid_t uid, gid_t gid) {
  // User namespace first: permits otherwise unprivileged mount/pid/net setup.
  const bool needs_namespace = p.mandatory.contains(IsolationRequirement::user_namespace) ||
      p.mandatory.contains(IsolationRequirement::mount_namespace) ||
      p.mandatory.contains(IsolationRequirement::pid_namespace) ||
      p.mandatory.contains(IsolationRequirement::network_namespace);
  if (needs_namespace) {
    const int e = setup_user_namespace(uid, gid);
    if (e) return e;
  }
  int flags = 0;
  if (p.mandatory.contains(IsolationRequirement::mount_namespace)) flags |= CLONE_NEWNS;
  if (p.private_root_enabled) flags |= CLONE_NEWPID;
  if (p.mandatory.contains(IsolationRequirement::pid_namespace)) flags |= CLONE_NEWPID;
  if (p.mandatory.contains(IsolationRequirement::network_namespace)) flags |= CLONE_NEWNET;
  if (flags && ::unshare(flags) != 0) return errno;
  if (flags & CLONE_NEWNS) {
    if (::mount(nullptr, "/", nullptr, MS_REC | MS_PRIVATE, nullptr) != 0) return errno;
    for (const auto& path : p.forbidden_host_paths) {
      // Whole-directory masking avoids a writable bind target and ensures
      // access(path) really fails, including for UID 0 in its user namespace.
      const auto delimiter = path.find_last_of('/');
      const std::string directory = delimiter == 0 ? "/" : path.substr(0, delimiter);
      // Never mount over kernel interfaces, device nodes or the executable
      // image tree. These requests require a proper root filesystem profile.
      const auto special = [](const std::string& value, const char* prefix) {
        const std::string base{prefix};
        return value == base || value.starts_with(base + "/");
      };
      if (directory == "/" || special(directory, "/proc") ||
          special(directory, "/dev") || special(directory, "/sys") ||
          special(directory, "/usr") || special(directory, "/lib") ||
          special(directory, "/lib64")) return EOPNOTSUPP;
      if (::mount("tmpfs", directory.c_str(), "tmpfs", MS_NOSUID | MS_NODEV | MS_NOEXEC,
                  "size=4096") != 0) return errno;
    }
  }
  return 0;
}

// A private mount namespace alone exposes the original host root. Pivot into
// a new tmpfs, unmount the old root and leave only a PID-namespace-scoped proc.
// This profile intentionally has NO host binaries, libraries or devices.
int setup_private_root(std::size_t fault_stage) {
  if (fault_stage == 12 || ::chdir("/") != 0) return fault_stage == 12 ? EIO : errno;
  if (fault_stage == 13 || ::mount("tmpfs", "/tmp", "tmpfs", MS_NOSUID | MS_NODEV | MS_NOEXEC,
              "size=8388608,mode=0700") != 0) return fault_stage == 13 ? EIO : errno;
  if (fault_stage == 14 || ::mkdir("/tmp/.previous", 0700) != 0) return fault_stage == 14 ? EIO : errno;
  if (fault_stage == 15 || ::mkdir("/tmp/proc", 0555) != 0) return fault_stage == 15 ? EIO : errno;
#ifdef SYS_pivot_root
  if (fault_stage == 16 || ::syscall(SYS_pivot_root, "/tmp", "/tmp/.previous") != 0) return fault_stage == 16 ? EIO : errno;
#else
  return ENOSYS;
#endif
  if (fault_stage == 17 || ::chdir("/") != 0) return fault_stage == 17 ? EIO : errno;
  if (fault_stage == 18 || ::umount2("/.previous", MNT_DETACH) != 0) return fault_stage == 18 ? EIO : errno;
  if (fault_stage == 19 || ::rmdir("/.previous") != 0) return fault_stage == 19 ? EIO : errno;
  // Deliberately leave /proc EMPTY and unmounted. A restricted kernel may
  // reject new procfs mounts ("mount too revealing"); never fall back to
  // binding the host /proc, which would reintroduce magic-link escapes.
  if (fault_stage == 20) return EIO;
  return 0;
}

int sanitize_standard_fds(std::size_t fault_stage) {
  // stdio descriptors may refer to arbitrary host files even though all
  // descriptors >=3 are close-on-exec. Do not pass them into a private root.
  // /dev/null is opened before pivot (the private root has no /dev nodes).
  const int nullfd = fault_stage == 10 ? -1 : ::open("/dev/null", O_RDWR | O_CLOEXEC);
  if (nullfd < 0) return fault_stage == 10 ? EIO : errno;
  for (int fd = 0; fd != 3; ++fd) {
    if (fault_stage == 11 || ::dup2(nullfd, fd) < 0 ||
        ::fcntl(fd, F_SETFD, 0) != 0) {
      const int error = errno;
      ::close(nullfd);
      return fault_stage == 11 ? EIO : error;
    }
  }
  if (nullfd > 2) ::close(nullfd);
  return 0;
}

int drop_privileges() {
  // A user namespace gives its owner capabilities inside that namespace.
  // Drop them before executing untrusted code so it cannot undo mounts.
  if (::prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0) return errno;
  for (int cap = 0; cap != 64; ++cap) {
    const int current = ::prctl(PR_CAPBSET_READ, cap, 0, 0, 0);
    if (current < 0 && errno == EINVAL) break;
    if (current < 0) return errno;
    // Nonprivileged callers cannot trim the bounding set. NNP plus clearing
    // effective/permitted caps still prevents acquiring extra power via exec.
    if (current == 1 && ::prctl(PR_CAPBSET_DROP, cap, 0, 0, 0) != 0 && errno != EPERM) return errno;
  }
  __user_cap_header_struct header{_LINUX_CAPABILITY_VERSION_3, 0};
  __user_cap_data_struct data[2]{};
  if (::syscall(SYS_capset, &header, data) != 0) return errno;
  return 0;
}

int setup_seccomp(const IsolationPolicy& p) {
  if (!p.mandatory.contains(IsolationRequirement::seccomp_filter)) return 0;
  // Reject alternate syscall ABIs before evaluating syscall numbers. This
  // prevents a 32-bit ABI from bypassing a 64-bit deny rule.
#if defined(__x86_64__)
  constexpr unsigned architecture = AUDIT_ARCH_X86_64;
#elif defined(__aarch64__)
  constexpr unsigned architecture = AUDIT_ARCH_AARCH64;
#else
  return EOPNOTSUPP;
#endif
  std::array<sock_filter, 11> instructions{};
  unsigned short size = 0;
  instructions[size++] = BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, arch));
  instructions[size++] = BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, architecture, 1, 0);
  instructions[size++] = BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS);
#if defined(__x86_64__)
  // AUDIT_ARCH_X86_64 alone also covers the x32 syscall convention.
  // Deny that ABI to avoid syscall-number ambiguity and policy bypass.
  instructions[size++] = BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, nr));
  instructions[size++] = BPF_JUMP(BPF_JMP | BPF_JSET | BPF_K, 0x40000000u, 0, 1);
  instructions[size++] = BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS);
#endif
  if (p.syscall_denial) {
    instructions[size++] = BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, nr));
    instructions[size++] = BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K,
                                      static_cast<unsigned>(p.syscall_denial->first), 0, 1);
    instructions[size++] = BPF_STMT(BPF_RET | BPF_K,
                 SECCOMP_RET_ERRNO | (static_cast<unsigned>(p.syscall_denial->second) & SECCOMP_RET_DATA));
  }
  instructions[size++] = BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
  sock_fprog program{size, instructions.data()};
  if (::prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &program) != 0) return errno;
  return 0;
}

int setup_descriptors() {
  // Even when the caller requested a different isolation primitive, an
  // inherited host filesystem/socket descriptor could bypass its protection.
  // Closing nonstandard FDs is therefore mandatory for ALL protected launches.
#ifdef SYS_close_range
  if (::syscall(SYS_close_range, 3u, ~0u, CLOSE_RANGE_CLOEXEC) == 0) return 0;
  return errno;
#else
  return ENOSYS;
#endif
}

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

// Install mappings before allocating executable or coverage descriptors.
int install_ipc_fds(int& status_fd, const PreparedFds& prepared) {
  if (prepared.entries.empty()) return 0;
  if (status_fd < 3 || std::any_of(prepared.entries.begin(), prepared.entries.end(),
          [&](const auto& entry) { return entry.target == status_fd; })) {
    const int moved = ::fcntl(status_fd, F_DUPFD_CLOEXEC, prepared.entries.back().target + 1);
    if (moved < 0) return errno;
    ::close(status_fd);
    status_fd = moved;
  }
  for (const auto& entry : prepared.entries) {
    if (::dup3(entry.snapshot, entry.target, O_CLOEXEC) < 0) return errno;
  }
#ifdef SYS_close_range
  // Close the original sources, peers and unrelated inherited descriptors
  // NOW, not just at exec: a PID-namespace wrapper must not keep an IPC peer
  // alive and prevent EOF. Only the mapped endpoints and setup channel remain.
  const auto close_gap = [&](unsigned first, unsigned last) -> int {
    if (first > last) return 0;
    const unsigned keep = static_cast<unsigned>(status_fd);
    if (keep >= first && keep <= last) {
      if (first < keep && ::syscall(SYS_close_range, first, keep - 1, 0u) != 0) return errno;
      if (keep < last && ::syscall(SYS_close_range, keep + 1, last, 0u) != 0) return errno;
    } else if (::syscall(SYS_close_range, first, last, 0u) != 0) return errno;
    return 0;
  };
  unsigned first = 3;
  for (const auto& entry : prepared.entries) {
    const auto target = static_cast<unsigned>(entry.target);
    if (const int error = close_gap(first, target - 1)) return error;
    first = target + 1;
  }
  return close_gap(first, ~0u);
#else
  return ENOSYS;
#endif
}

int await_exec(int fd) {
  bool ready = false;
  for (;;) {
    SetupError report{};
    ssize_t n;
    do { n = ::recv(fd, &report, sizeof(report), MSG_TRUNC); } while (n < 0 && errno == EINTR);
    if (n == 0) return ready ? 0 : EIO;
    if (n != sizeof(report)) return EIO;
    if (report.code != 0) return report.code;
    if (ready) return EIO;
    ready = true;
  }
}
[[noreturn]] void child_failure(int fd, int error) {
  SetupError report{error};
  (void)::send(fd, &report, sizeof(report), MSG_NOSIGNAL);
  ::_exit((flush_child_coverage(), 127));
}

void report_ready(int fd) {
  const SetupError report{0};
  if (::send(fd, &report, sizeof(report), MSG_NOSIGNAL) != sizeof(report))
    child_failure(fd, errno ? errno : EIO);
}

[[noreturn]] void child_exec(int fd, const IsolationPolicy& policy,
                            const char* executable, char* const* argv,
                            uid_t uid, gid_t gid, std::size_t fault_stage,
                            const PreparedFds& prepared) try {
  // Retain an O_PATH capability to the exact executable before the root is
  // changed. O_CLOEXEC guarantees it will not remain accessible to payloads.
  const bool private_root = policy.private_root_enabled;
  if (const int error = install_ipc_fds(fd, prepared)) child_failure(fd, error);
  // Neither the PID wrapper nor the payload may retain host stdio.
  if (private_root) {
    if (const int error = sanitize_standard_fds(fault_stage)) child_failure(fd, error);
  }
  const int execfd = private_root ? ::open(executable, O_PATH | O_CLOEXEC) : -1;
  if (private_root && execfd < 0) child_failure(fd, errno);
#if defined(WORKERS_GCOV_CHILD_FLUSH)
  // The returned O_CLOEXEC FD is kept alive through setup and gcov flush.
  // Child failure exits also close it; successful exec closes it atomically.
  if (configure_child_gcov(private_root, fault_stage) < 0) child_failure(fd, EIO);
#endif
  const int setup = setup_namespaces(policy, uid, gid);
  if (setup) child_failure(fd, setup);
  if (fault_stage == 7) child_failure(fd, EPERM);
  if (policy.mandatory.contains(IsolationRequirement::pid_namespace) || private_root) {
    int pair[2];
    if (fault_stage == 5) errno = EMFILE;
    if (fault_stage == 5 ||
        ::socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair) != 0)
      child_failure(fd, errno);
    const pid_t grandchild = fault_stage == 6 ? (errno = EAGAIN, -1) : ::fork();
    if (grandchild < 0) child_failure(fd, errno);
    if (grandchild > 0) {
      ::close(pair[1]);
      for (const auto& entry : prepared.entries) ::close(entry.target);
      if (execfd >= 0) ::close(execfd);
      const int outcome = await_exec(pair[0]);
      ::close(pair[0]);
      if (outcome) child_failure(fd, outcome);
      report_ready(fd);
      ::close(fd);
      int status = 0;
      while (::waitpid(grandchild, &status, 0) < 0 && errno == EINTR) {}
      ::_exit((flush_child_coverage(), WIFEXITED(status) ? WEXITSTATUS(status) : 128));
    }
    ::close(pair[0]);
    ::close(fd);
    fd = pair[1];
  }
  if (private_root) {
    const int root = setup_private_root(fault_stage);
    if (root) child_failure(fd, root);
#if defined(WORKERS_GCOV_CHILD_FLUSH)
    // Coverage-only deterministic dry-run of the pre-exec working-directory
    // restoration. The real final dump happens in child_failure; no host FD
    // survives exec. This exercises post-dump cleanup before the dump itself.
    if (fault_stage == 24) {
      flush_child_coverage(false);
      child_failure(fd, EIO);
    }
#endif
  }
  const int privileges = drop_privileges();
  if (privileges) child_failure(fd, privileges);
  if (fault_stage == 8) child_failure(fd, EINVAL);
  const int filter = setup_seccomp(policy);
  if (filter) child_failure(fd, filter);
  const int descriptors = setup_descriptors();
  if (descriptors) child_failure(fd, descriptors);
  // Only the explicit target slots cross exec. The setup channel, executable
  // capability and coverage FD stay CLOEXEC, including in private-root mode.
  for (const auto& entry : prepared.entries) {
    if (::fcntl(entry.target, F_SETFD, 0) != 0) child_failure(fd, errno);
  }
  report_ready(fd);
  // execv has only a failure return. Report it through the setup channel.
  if (private_root) {
#ifdef SYS_execveat
    if (fault_stage == 21) child_failure(fd, EIO);
    // Fault stage 25 deliberately retains a real invalid-image exec attempt
    // while deferring gcov to child_failure, so the errno-reporting line is
    // measured instead of being lost after the normal successful-exec flush.
    if (fault_stage != 25) flush_child_coverage();
    ::syscall(SYS_execveat, execfd, "", argv, environ, AT_EMPTY_PATH);
    child_failure(fd, errno);
#else
    child_failure(fd, ENOSYS);
#endif
  } else {
    // execv only returns on failure. Handle the error unconditionally;
    // there is no fictitious executable branch after a successful exec.
    if (fault_stage != 25) flush_child_coverage();
    ::execv(executable, argv);
    child_failure(fd, errno);
  }

} catch (...) { child_failure(fd, EIO); }

// This executable starts with a fresh runtime and an empty loader environment.
// Only the three control slots and explicitly staged IPC endpoints are present.
[[noreturn]] void run_launcher() {
  if (::fcntl(status_slot, F_SETFD, FD_CLOEXEC) != 0) child_failure(status_slot, errno);
  char token{};
  ssize_t received;
  do { received = ::recv(gate_slot, &token, 1, 0); } while (received < 0 && errno == EINTR);
  ::close(gate_slot);
  if (received != 1 || token != 'G') child_failure(status_slot, EPERM);
  struct stat info{};
  constexpr int seals = F_SEAL_WRITE | F_SEAL_GROW | F_SEAL_SHRINK | F_SEAL_SEAL;
  if (::fstat(config_slot, &info) != 0 || info.st_size <= 0 ||
      static_cast<std::uint64_t>(info.st_size) > max_config ||
      ::fcntl(config_slot, F_GET_SEALS) != seals) child_failure(status_slot, EINVAL);
  std::vector<char> bytes(static_cast<std::size_t>(info.st_size));
  std::size_t offset = 0;
  while (offset < bytes.size()) {
    const auto n = ::read(config_slot, bytes.data() + offset, bytes.size() - offset);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) child_failure(status_slot, EIO);
    offset += static_cast<std::size_t>(n);
  }
  ::close(config_slot);
  Config config;
  if (!decode(bytes, config)) child_failure(status_slot, EINVAL);
  if (config.fault_stage == 26) { for (;;) ::pause(); } // deterministic timeout probe
  PreparedFds prepared;
  prepared.entries.reserve(config.targets.size());
  const int highest = std::max(first_ipc_slot + static_cast<int>(config.targets.size()),
                               config.targets.empty() ? 2 : config.targets.back());
  for (std::size_t i = 0; i < config.targets.size(); ++i) {
    const int source = first_ipc_slot + static_cast<int>(i);
    const int snapshot = ::fcntl(source, F_DUPFD_CLOEXEC, highest + 1);
    if (snapshot < 0) child_failure(status_slot, errno);
    prepared.entries.push_back({source, config.targets[i], snapshot});
  }
  std::vector<char*> argv, env;
  for (auto& arg : config.arguments) argv.push_back(arg.data());
  argv.push_back(nullptr);
  for (auto& entry : config.environment) env.push_back(entry.data());
  env.push_back(nullptr);
  // Restore the payload environment only after the trusted helper has execed.
  environ = env.data();
  child_exec(status_slot, config.policy, argv.front(), argv.data(), ::getuid(), ::getgid(),
             config.fault_stage, prepared);
}
} // namespace
} // namespace Workers::runtime
int main() {
  try { Workers::runtime::run_launcher(); }
  catch (...) { Workers::runtime::child_failure(Workers::runtime::isolation_launch_detail::status_slot, EIO); }
}
