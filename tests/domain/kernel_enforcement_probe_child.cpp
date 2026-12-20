// Independent observations from the actually executed child. Never use
// parent-reported "enforced" metadata as the sole isolation proof.
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <linux/capability.h>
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
std::string ns_link(const std::string& name) {
  const auto path = "/proc/self/ns/" + name;
  char buffer[256]{};
  const auto size = ::readlink(path.c_str(), buffer, sizeof(buffer) - 1);
  return size > 0 ? std::string(buffer, static_cast<std::size_t>(size)) : std::string{};
}
int number(const char* value) { return std::atoi(value); }
}

int main(int argc, char** argv) {
  if (argc < 2) return 40;
  const std::string mode = argv[1];
  if (mode == "namespace" && argc == 4) {
    const auto actual = ns_link(argv[2]);
    return !actual.empty() && actual != argv[3] ? 0 : 41;
  }
  if (mode == "seccomp") {
    // PR_GET_SECCOMP == 2 is a kernel-observed seccomp BPF filter.
    return ::prctl(PR_GET_SECCOMP, 0, 0, 0, 0) == 2 ? 0 : 42;
  }
  if (mode == "no-new-privs") {
    return ::prctl(PR_GET_NO_NEW_PRIVS, 0, 0, 0, 0) == 1 ? 0 : 43;
  }
  if (mode == "dropped-capabilities") {
    if (::prctl(PR_GET_NO_NEW_PRIVS, 0, 0, 0, 0) != 1) return 50;
    __user_cap_header_struct header{_LINUX_CAPABILITY_VERSION_3, 0};
    __user_cap_data_struct caps[2]{};
    if (::syscall(SYS_capget, &header, caps) != 0) return 51;
    if (caps[0].effective || caps[1].effective ||
        caps[0].permitted || caps[1].permitted) return 52;
    return ::prctl(PR_CAPBSET_READ, CAP_SYS_ADMIN, 0, 0, 0) == 0 ? 0 : 53;
  }
  if (mode == "deny-x32") {
#if defined(__x86_64__)
    const pid_t probe = ::fork();
    if (probe < 0) return 54;
    if (probe == 0) {
      (void)::syscall(SYS_getppid | 0x40000000u);
      ::_exit(55);
    }
    int result = 0;
    if (::waitpid(probe, &result, 0) != probe) return 56;
    return WIFSIGNALED(result) && WTERMSIG(result) == SIGSYS ? 0 : 57;
#else
    return 0;
#endif
  }
  if (mode == "deny-getppid") {
    errno = 0;
    const long result = ::syscall(SYS_getppid);
    return result == -1 && errno == EPERM ? 0 : 44;
  }
  if (mode == "combined-security" && argc == 4) {
    const auto net = ns_link("net");
    if (net.empty() || net == argv[2]) return 80;
    if (::prctl(PR_GET_SECCOMP, 0, 0, 0, 0) != 2 ||
        ::prctl(PR_GET_NO_NEW_PRIVS, 0, 0, 0, 0) != 1) return 81;
    errno = 0;
    if (::syscall(SYS_getppid) != -1 || errno != EPERM) return 82;
    std::ifstream input("/proc/self/cgroup");
    std::string line;
    while (std::getline(input, line)) {
      if (line.starts_with("0::/")) return line.substr(3) != argv[3] ? 0 : 83;
    }
    return 84;
  }
  if (mode == "forbidden-file" && argc == 3) {
    // ENOENT/EACCES is acceptable; a visible readable host file is not.
    return ::access(argv[2], R_OK) == -1 ? 0 : 45;
  }
  if (mode == "fd-closed" && argc == 3) {
    errno = 0;
    return ::fcntl(number(argv[2]), F_GETFD) == -1 && errno == EBADF ? 0 : 46;
  }
  if (mode == "network-loopback" && argc == 3) {
    int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return 47; // Fail rather than call socket denial evidence.
    sockaddr_in destination{};
    destination.sin_family = AF_INET;
    destination.sin_port = htons(static_cast<std::uint16_t>(number(argv[2])));
    destination.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    // Parent test first verifies a reachable listener on the supplied port.
    const int rc = ::connect(fd, reinterpret_cast<sockaddr*>(&destination), sizeof(destination));
    ::close(fd);
    return rc < 0 ? 0 : 48;
  }
  // preview.5 independent private-root observations. Every path below belongs to
  // the test fixture; failures cannot expose or modify unrelated host files.
  if (mode == "private-root-different" && argc == 4) {
    struct stat child_root{};
    if (::stat("/", &child_root) != 0) return 71;
    const auto host_dev = std::strtoull(argv[2], nullptr, 10);
    const auto host_ino = std::strtoull(argv[3], nullptr, 10);
    return child_root.st_dev != host_dev || child_root.st_ino != host_ino ? 0 : 72;
  }
  if (mode == "private-root-invisible" && argc == 3) {
    return ::access(argv[2], R_OK) == -1 ? 0 : 73;
  }
  if (mode == "private-root-relative" && argc == 3) {
    // Relative access from an inherited host working directory must not leak.
    return ::access(argv[2], R_OK) == -1 ? 0 : 74;
  }
  if (mode == "private-root-proc-alias" && argc == 3) {
    const std::string alias = std::string("/proc/self/root") + argv[2];
    return ::access(alias.c_str(), R_OK) == -1 ? 0 : 75;
  }
  if (mode == "private-root-fd-zero") {
    // The test owns fd 0 and points it at a host fixture. Untrusted children
    // must not see its contents unless an explicit allowlist authorizes it.
    char buffer[32]{};
    const ssize_t n = ::read(STDIN_FILENO, buffer, sizeof(buffer));
    return n <= 0 ? 0 : 76;
  }
  if (mode == "private-root-write" && argc == 3) {
    // The path is inside a private mkdtemp-owned fixture directory.
    const int fd = ::open(argv[2], O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) return 0; // Host path not writable/visible.
    (void)::write(fd, "leak", 4);
    ::close(fd);
    return 77; // A host path was reached, regardless of whether write worked.
  }
  if (mode == "private-root-cwd") {
    char buffer[4096]{};
    const char* const cwd = ::getcwd(buffer, sizeof(buffer));
    // No inherited host cwd may remain visible as an absolute host path.
    return cwd && std::string(cwd) == "/" ? 0 : 78;
  }
  if (mode == "hold") {
    for (;;) ::pause();
  }
  return 49;
}

