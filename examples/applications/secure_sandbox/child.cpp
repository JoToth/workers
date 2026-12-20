// Independent observations from the actually executed child. Never use
// parent-reported "enforced" metadata as the sole isolation proof.
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <linux/capability.h>
#include <linux/seccomp.h>
#include <signal.h>
#include <sys/wait.h>
#include <fstream>
#include <string>
#include <sys/prctl.h>
#include <sys/ptrace.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <netinet/in.h>

namespace {
// Stable child exit-status contract; keep numeric values compatible with existing tests.
enum ProbeExitCode : int {
  success = 0,
  missing_mode = 40,
  namespace_not_distinct = 41,
  seccomp_filter_not_active = 42,
  no_new_privileges_not_active = 43,
  getppid_not_denied = 44,
  forbidden_file_readable = 45,
  inherited_descriptor_not_closed = 46,
  loopback_socket_creation_failed = 47,
  loopback_connection_succeeded = 48,
  unknown_mode_or_invalid_arguments = 49,
  capability_probe_no_new_privileges_missing = 50,
  capability_query_failed = 51,
  effective_or_permitted_capabilities_remain = 52,
  sys_admin_bounding_set_not_cleared = 53,
  x32_probe_fork_failed = 54,
  x32_probe_unexpectedly_returned = 55,
  x32_probe_wait_failed = 56,
  x32_probe_not_killed_by_sigsys = 57,
  root_stat_failed = 71,
  root_identity_unchanged = 72,
  private_root_host_file_readable = 73,
  private_root_relative_file_readable = 74,
  private_root_proc_alias_readable = 75,
  private_root_stdin_readable = 76,
  private_root_host_path_reached = 77,
  private_root_cwd_not_root = 78,
  combined_network_namespace_not_distinct = 80,
  combined_seccomp_or_no_new_privileges_missing = 81,
  combined_getppid_not_denied = 82,
  combined_cgroup_unchanged = 83,
  combined_cgroup_membership_missing = 84,
  sandbox_network_namespace_not_distinct = 85,
  sandbox_network_socket_creation_failed = 86,
  sandbox_network_denial_not_verified = 87,
  fork_probe_stop_failed = 88,
  fork_probe_unexpected_errno = 89,
  fork_probe_unexpectedly_succeeded = 90,
};
constexpr int no_new_privileges_enabled = 1;

std::string ns_link(const std::string& name) {
  const auto path = "/proc/self/ns/" + name;
  char buffer[256]{};
  const auto size = ::readlink(path.c_str(), buffer, sizeof(buffer) - 1);
  return size > 0 ? std::string(buffer, static_cast<std::size_t>(size)) : std::string{};
}
int number(const char* value) { return std::atoi(value); }
}

int main(int argc, char** argv) {
  if (argc < 2) return ProbeExitCode::missing_mode;
  const std::string mode = argv[1];
  if (mode == "namespace" && argc == 4) {
    const auto actual = ns_link(argv[2]);
    return !actual.empty() && actual != argv[3] ? ProbeExitCode::success : ProbeExitCode::namespace_not_distinct;
  }
  if (mode == "seccomp") {
    // SECCOMP_MODE_FILTER is a kernel-observed seccomp BPF filter.
    return ::prctl(PR_GET_SECCOMP, 0, 0, 0, 0) == SECCOMP_MODE_FILTER ? ProbeExitCode::success : ProbeExitCode::seccomp_filter_not_active;
  }
  if (mode == "no-new-privs") {
    return ::prctl(PR_GET_NO_NEW_PRIVS, 0, 0, 0, 0) == no_new_privileges_enabled ? ProbeExitCode::success : ProbeExitCode::no_new_privileges_not_active;
  }
  if (mode == "dropped-capabilities") {
    if (::prctl(PR_GET_NO_NEW_PRIVS, 0, 0, 0, 0) != no_new_privileges_enabled) return ProbeExitCode::capability_probe_no_new_privileges_missing;
    __user_cap_header_struct header{_LINUX_CAPABILITY_VERSION_3, 0};
    __user_cap_data_struct caps[2]{};
    if (::syscall(SYS_capget, &header, caps) != 0) return ProbeExitCode::capability_query_failed;
    if (caps[0].effective || caps[1].effective ||
        caps[0].permitted || caps[1].permitted) return ProbeExitCode::effective_or_permitted_capabilities_remain;
    return ::prctl(PR_CAPBSET_READ, CAP_SYS_ADMIN, 0, 0, 0) == 0 ? ProbeExitCode::success : ProbeExitCode::sys_admin_bounding_set_not_cleared;
  }
  if (mode == "deny-x32") {
#if defined(__x86_64__)
    const pid_t probe = ::fork();
    if (probe < 0) return ProbeExitCode::x32_probe_fork_failed;
    if (probe == 0) {
      (void)::syscall(SYS_getppid | 0x40000000u);
      ::_exit(ProbeExitCode::x32_probe_unexpectedly_returned);
    }
    int result = 0;
    if (::waitpid(probe, &result, 0) != probe) return ProbeExitCode::x32_probe_wait_failed;
    return WIFSIGNALED(result) && WTERMSIG(result) == SIGSYS ? ProbeExitCode::success : ProbeExitCode::x32_probe_not_killed_by_sigsys;
#else
    return ProbeExitCode::success;
#endif
  }
  if (mode == "deny-getppid") {
    errno = 0;
    const long result = ::syscall(SYS_getppid);
    return result == -1 && errno == EPERM ? ProbeExitCode::success : ProbeExitCode::getppid_not_denied;
  }
  if (mode == "combined-security" && argc == 4) {
    const auto net = ns_link("net");
    if (net.empty() || net == argv[2]) return ProbeExitCode::combined_network_namespace_not_distinct;
    if (::prctl(PR_GET_SECCOMP, 0, 0, 0, 0) != SECCOMP_MODE_FILTER ||
        ::prctl(PR_GET_NO_NEW_PRIVS, 0, 0, 0, 0) != no_new_privileges_enabled) return ProbeExitCode::combined_seccomp_or_no_new_privileges_missing;
    errno = 0;
    if (::syscall(SYS_getppid) != -1 || errno != EPERM) return ProbeExitCode::combined_getppid_not_denied;
    std::ifstream input("/proc/self/cgroup");
    std::string line;
    while (std::getline(input, line)) {
      if (line.starts_with("0::/")) return line.substr(3) != argv[3] ? ProbeExitCode::success : ProbeExitCode::combined_cgroup_unchanged;
    }
    return ProbeExitCode::combined_cgroup_membership_missing;
  }
  if (mode == "forbidden-file" && argc == 3) {
    // ENOENT/EACCES is acceptable; a visible readable host file is not.
    return ::access(argv[2], R_OK) == -1 ? ProbeExitCode::success : ProbeExitCode::forbidden_file_readable;
  }
  if (mode == "fd-closed" && argc == 3) {
    errno = 0;
    return ::fcntl(number(argv[2]), F_GETFD) == -1 && errno == EBADF ? ProbeExitCode::success : ProbeExitCode::inherited_descriptor_not_closed;
  }
  if (mode == "sandbox-network" && argc == 4) {
    const auto actual = ns_link("net");
    if (actual.empty() || actual == argv[2]) return ProbeExitCode::sandbox_network_namespace_not_distinct;
    const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return ProbeExitCode::sandbox_network_socket_creation_failed;
    sockaddr_in destination{};
    destination.sin_family = AF_INET;
    destination.sin_port = htons(static_cast<std::uint16_t>(number(argv[3])));
    destination.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    const int rc = ::connect(fd, reinterpret_cast<sockaddr*>(&destination), sizeof(destination));
    const int reason = errno;
    ::close(fd);
    return rc == -1 && (reason == ENETUNREACH || reason == ECONNREFUSED ||
                        reason == EHOSTUNREACH || reason == EACCES || reason == EPERM) ? ProbeExitCode::success : ProbeExitCode::sandbox_network_denial_not_verified;
  }
  if (mode == "sandbox-fork-limit" && argc == 2) {
    if (::raise(SIGSTOP) != 0) return ProbeExitCode::fork_probe_stop_failed;
    errno = 0;
    const pid_t probe = ::fork();
    if (probe < 0) return errno == EAGAIN ? ProbeExitCode::success : ProbeExitCode::fork_probe_unexpected_errno;
    if (probe == 0) ::_exit(ProbeExitCode::success);
    int status{};
    while (::waitpid(probe, &status, 0) < 0 && errno == EINTR) {}
    return ProbeExitCode::fork_probe_unexpectedly_succeeded;
  }
  if (mode == "network-loopback" && argc == 3) {
    int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return ProbeExitCode::loopback_socket_creation_failed; // Fail rather than call socket denial evidence.
    sockaddr_in destination{};
    destination.sin_family = AF_INET;
    destination.sin_port = htons(static_cast<std::uint16_t>(number(argv[2])));
    destination.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    // Parent test first verifies a reachable listener on the supplied port.
    const int rc = ::connect(fd, reinterpret_cast<sockaddr*>(&destination), sizeof(destination));
    ::close(fd);
    return rc < 0 ? ProbeExitCode::success : ProbeExitCode::loopback_connection_succeeded;
  }
  // preview.5 independent private-root observations. Every path below belongs to
  // the test fixture; failures cannot expose or modify unrelated host files.
  if (mode == "private-root-different" && argc == 4) {
    struct stat child_root{};
    if (::stat("/", &child_root) != 0) return ProbeExitCode::root_stat_failed;
    const auto host_dev = std::strtoull(argv[2], nullptr, 10);
    const auto host_ino = std::strtoull(argv[3], nullptr, 10);
    return child_root.st_dev != host_dev || child_root.st_ino != host_ino ? ProbeExitCode::success : ProbeExitCode::root_identity_unchanged;
  }
  if (mode == "private-root-invisible" && argc == 3) {
    return ::access(argv[2], R_OK) == -1 ? ProbeExitCode::success : ProbeExitCode::private_root_host_file_readable;
  }
  if (mode == "private-root-relative" && argc == 3) {
    // Relative access from an inherited host working directory must not leak.
    return ::access(argv[2], R_OK) == -1 ? ProbeExitCode::success : ProbeExitCode::private_root_relative_file_readable;
  }
  if (mode == "private-root-proc-alias" && argc == 3) {
    const std::string alias = std::string("/proc/self/root") + argv[2];
    return ::access(alias.c_str(), R_OK) == -1 ? ProbeExitCode::success : ProbeExitCode::private_root_proc_alias_readable;
  }
  if (mode == "private-root-fd-zero") {
    // The test owns fd 0 and points it at a host fixture. Untrusted children
    // must not see its contents unless an explicit allowlist authorizes it.
    char buffer[32]{};
    const ssize_t n = ::read(STDIN_FILENO, buffer, sizeof(buffer));
    return n <= 0 ? ProbeExitCode::success : ProbeExitCode::private_root_stdin_readable;
  }
  if (mode == "private-root-write" && argc == 3) {
    // The path is inside a private mkdtemp-owned fixture directory.
    const int fd = ::open(argv[2], O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) return ProbeExitCode::success; // Host path not writable/visible.
    (void)::write(fd, "leak", 4);
    ::close(fd);
    return ProbeExitCode::private_root_host_path_reached; // A host path was reached, regardless of whether write worked.
  }
  if (mode == "private-root-cwd") {
    char buffer[4096]{};
    const char* const cwd = ::getcwd(buffer, sizeof(buffer));
    // No inherited host cwd may remain visible as an absolute host path.
    return cwd && std::string(cwd) == "/" ? ProbeExitCode::success : ProbeExitCode::private_root_cwd_not_root;
  }
  if (mode == "hold") {
    for (;;) ::pause();
  }
  return ProbeExitCode::unknown_mode_or_invalid_arguments;
}

