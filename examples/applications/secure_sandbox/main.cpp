// Installed public API only; success requires independent kernel observations.
#include <Workers/runtime/linux_isolation.hpp>
#include <Workers/runtime/native_cgroup_bootstrap.hpp>
#include <Workers/runtime/native_cgroup_owner_socket.hpp>
#include <Workers/runtime/native_cgroup_owner_server.hpp>
#ifdef WORKERS_OWNER_LAUNCH_FIXTURE
#include "fixture_client.hpp"
#endif
#include <arpa/inet.h>
#include <chrono>
#include <charconv>
#include <string_view>
#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <fcntl.h>
#include <fstream>
#include <iostream>
#include <signal.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
namespace {
using namespace Workers::runtime;
using namespace std::chrono_literals;
namespace fs = std::filesystem;
struct Fd {
  int fd;
  explicit Fd(int value) : fd(value) {}
  ~Fd() { if (fd >= 0) ::close(fd); }
  Fd(const Fd&) = delete;
  Fd& operator=(const Fd&) = delete;
};
bool fail(const std::string& msg) { std::cerr << "Secure Sandbox: " << msg << '\n'; return false; }
std::optional<DomainHandle> running(Supervisor& s, DomainHandle parent) {
  auto d = s.create_domain(parent, CapabilitySet::of({Capability::create_domain}));
  if (!d || !s.start_domain(*d)) return std::nullopt;
  return d;
}
struct Sandbox {
  Supervisor s;
  LinuxIsolation isolation{s};
  std::optional<DomainHandle> domain = running(s, s.root());
  int pid = -1;
  bool launch(const IsolationPolicy& p, const std::string& child, const std::vector<std::string>& args) {
    if (!domain) return fail("cannot start domain");
    const auto r = isolation.launch(*domain, p, child, args);
    if (r.status != LaunchStatus::enforced || !r.child_pid)
      return fail("launch not enforced; status=" + std::to_string(static_cast<int>(r.status)) + " kernel errno=" + std::to_string(LinuxIsolation::last_kernel_setup_errno()));
    pid = *r.child_pid;
    for (auto requirement : p.mandatory) if (!r.enforced_restrictions.contains(requirement)) return fail("missing restriction");
    return true;
  }
  // The library owns the child: observe exit without reaping.
  bool observe(int flags, int code, int status) const {
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (std::chrono::steady_clock::now() < deadline) {
      siginfo_t info{};
      if (::waitid(P_PID, static_cast<id_t>(pid), &info, flags | WNOHANG) < 0) {
        if (errno == EINTR) continue;
        return fail("waitid errno=" + std::to_string(errno));
      }
      if (info.si_pid != 0) {
        if (info.si_code == code && info.si_status == status) return true;
        return fail("unexpected child state code=" + std::to_string(info.si_code) + " status=" + std::to_string(info.si_status));
      }
      std::this_thread::sleep_for(10ms);
    }
    return fail("child observation timed out");
  }
  bool exited() const { return observe(WEXITED | WNOWAIT, CLD_EXITED, 0); }
  bool cleanup() {
    if (!isolation.stop(*domain) || isolation.has_kernel_attestation(*domain)) return fail("cleanup failed");
    int status{}; errno = 0;
    if (::waitpid(pid, &status, WNOHANG) != -1 || errno != ECHILD) return fail("reap not verified");
    return true;
  }
};
bool seccomp(const std::string& child) {
  if (::syscall(SYS_getppid) <= 0) return fail("host getppid control failed");
  Sandbox s; IsolationPolicy p; p.deny_syscall(SYS_getppid, EPERM);
  if (!s.launch(p, child, {"deny-getppid"}) || !s.exited() || !s.cleanup()) return false;
  std::cout << "seccomp_denied=1 child_reaped=1\n"; return true;
}
bool fds(const std::string& child) {
  char path[] = "/tmp/workers-sandbox-fd-XXXXXX";
  Fd file(::mkstemp(path));
  if (file.fd < 0 || ::unlink(path) != 0) return fail("owned fixture setup failed");
  Fd inherited(::fcntl(file.fd, F_DUPFD, 64));
  char actual{};
  if (inherited.fd < 0 || ::fcntl(inherited.fd, F_GETFD) != 0 || ::pwrite(inherited.fd, "W", 1, 0) != 1 ||
      ::pread(inherited.fd, &actual, 1, 0) != 1 || actual != 'W') return fail("inheritable host fd control failed");
  Sandbox s; IsolationPolicy p; p.require(IsolationRequirement::close_inherited_fds);
  if (!s.launch(p, child, {"fd-closed", std::to_string(inherited.fd)}) || !s.exited() || !s.cleanup()) return false;
  std::cout << "host_fd_readable=1 child_fd_closed=1 child_reaped=1\n"; return true;
}
bool network(const std::string& child) {
  Fd listener(::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0));
  sockaddr_in address{}; address.sin_family = AF_INET; address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  socklen_t size = sizeof(address);
  if (listener.fd < 0 || ::bind(listener.fd, reinterpret_cast<sockaddr*>(&address), size) || ::listen(listener.fd, 4) ||
      ::getsockname(listener.fd, reinterpret_cast<sockaddr*>(&address), &size)) return fail("host listener setup failed");
  {
    Fd control(::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0));
    if (control.fd < 0 || ::connect(control.fd, reinterpret_cast<sockaddr*>(&address), size)) return fail("host listener unreachable");
    Fd accepted(::accept4(listener.fd, nullptr, nullptr, SOCK_CLOEXEC));
    if (accepted.fd < 0) return fail("host accept failed");
  }
  char buf[256]{}; const auto n = ::readlink("/proc/self/ns/net", buf, sizeof(buf));
  if (n <= 0 || n >= static_cast<ssize_t>(sizeof(buf))) return fail("host namespace not observed");
  Sandbox s; IsolationPolicy p; p.deny_network_egress();
  if (!s.launch(p, child, {"sandbox-network", std::string(buf, n), std::to_string(ntohs(address.sin_port))}) || !s.exited() || !s.cleanup()) return false;
  std::cout << "host_listener_reachable=1 network_namespace_distinct=1 child_connect_denied=1 child_reaped=1\n"; return true;
}
std::optional<std::string> membership(int pid) {
  std::ifstream input("/proc/" + std::to_string(pid) + "/cgroup"); std::string line;
  while (std::getline(input, line)) if (line.starts_with("0::/")) return line.substr(3);
  return std::nullopt;
}
std::string line_at(const fs::path& path) { std::ifstream input(path); std::string line; std::getline(input, line); return line; }
std::optional<unsigned long long> events(const fs::path& path) {
  std::ifstream input(path / "pids.events"); std::string key; unsigned long long value{};
  while (input >> key >> value) if (key == "max") return value;
  return std::nullopt;
}
bool limits(const std::string& child, bool owner_service = false) {
  NativeCgroupBootstrap bootstrap; // outlives isolation and its managed children
  Sandbox s;
  const char* explicit_root = owner_service ? nullptr : std::getenv("WORKERS_TEST_DELEGATED_CGROUP_ROOT");
  if (explicit_root) {
    if (!s.isolation.set_delegated_cgroup_root(explicit_root)) return fail("invalid delegated root");
  } else {
    if (const int error = bootstrap.acquire()) {
#ifdef WORKERS_OWNER_LAUNCH_FIXTURE
      // Explicitly test-configured build only. A descriptor is not production authorization.
      if (!owner_service && error == EBUSY && bootstrap.cleanup_errno() == 0) {
        if (const char* endpoint = std::getenv("WORKERS_TEST_OWNER_FD")) {
          const int fd = owner_fixture::fixture_fd(endpoint);
          if (fd < 0) return fail("invalid test owner descriptor");
          owner_fixture::Adapter adapter(fd);
          NativeCgroupOwnerLaunch launch(adapter);
          const auto result = launch.launch();
          if (result.status != OwnerLaunchStatus::completed)
            return fail("fixture owner launch errno=" + std::to_string(result.error));
          std::cout << owner_fixture::success;
          return true;
        }
      }
#endif
      return fail("native bootstrap errno=" + std::to_string(error) + " rollback errno=" + std::to_string(bootstrap.cleanup_errno()));
    }
    if (!s.isolation.set_delegated_cgroup_root(bootstrap.root())) return fail("invalid native delegated root");
  }
  IsolationPolicy p; p.restrict_memory_bytes(64ULL * 1024 * 1024); p.restrict_process_count(1);
  if (owner_service) p.require(IsolationRequirement::close_inherited_fds);
  // The child stops before attempting fork; consume only the stop notification.
  if (!s.launch(p, child, {"sandbox-fork-limit"}) || !s.observe(WSTOPPED, CLD_STOPPED, SIGSTOP)) return false;
  if (!s.isolation.has_kernel_attestation(*s.domain)) return fail("live cgroup attestation absent");
  const auto host = membership(::getpid()), member = membership(s.pid);
  if (!host || !member || *host == *member) return fail("distinct live cgroup not observed");
  const auto path = fs::path("/sys/fs/cgroup") / fs::path(*member).relative_path();
  const auto before = events(path);
  if (line_at(path / "memory.max") != "67108864" || line_at(path / "pids.max") != "1" || !before)
    return fail("kernel controller values or event counter not verified");
  if (::kill(s.pid, SIGCONT) != 0 || !s.exited()) return fail("fork denial not verified");
  const auto after = events(path);
  if (!after || *after <= *before) return fail("pids.events max did not increment");
  if (!s.cleanup()) return false;
  std::error_code ec;
  if (fs::exists(path, ec) || ec) return fail("owned cgroup removal not verified");
  if (!explicit_root) {
    const auto runner = fs::path("/sys/fs/cgroup") / fs::path(*host).relative_path();
    const auto original = bootstrap.root();
    if (const int error = bootstrap.close()) return fail("native cleanup errno=" + std::to_string(error));
    const auto restored = membership(::getpid());
    std::ifstream controller_state(fs::path(original) / "cgroup.subtree_control");
    std::string enabled;
    if (!controller_state.is_open()) return fail("native controller cleanup unreadable");
    std::getline(controller_state, enabled);
    if (!restored || fs::path("/sys/fs/cgroup") / fs::path(*restored).relative_path() != fs::path(original) ||
        fs::exists(runner, ec) || ec || controller_state.bad() || !enabled.empty())
      return fail("native runner cleanup not verified");
  }
  std::cout << "distinct_cgroup=1 memory_max=67108864 pids_max=1 fork_denied=1 pids_event=1 child_reaped=1 cgroup_removed=1\n"; return true;
}
bool fail_closed(const std::string& child) {
  Supervisor s; LinuxIsolation isolation{s};
  const auto ancestor = running(s, s.root());
  if (!ancestor) return fail("cannot start ancestor");
  const auto d = running(s, *ancestor), independent = running(s, s.root());
  if (!d || !independent) return fail("cannot start domains");
  IsolationPolicy narrow; narrow.restrict_process_count(1);
  IsolationPolicy wide; wide.restrict_process_count(2);
  if (!isolation.set_policy(*ancestor, narrow) || isolation.validate(*ancestor, *d, wide) != PolicyDecision::denied) return fail("widening not denied");
  const auto a = isolation.launch(*d, wide, child, {"hold"});
  IsolationPolicy invalid; invalid.restrict_memory_bytes(0);
  const auto b = isolation.launch(*independent, invalid, child, {"hold"});
  if (a.status != LaunchStatus::denied || b.status != LaunchStatus::denied || a.child_pid || b.child_pid ||
      !a.enforced_restrictions.empty() || !b.enforced_restrictions.empty() || isolation.has_kernel_attestation(*d) || isolation.has_kernel_attestation(*independent)) return fail("denial not clean");
  std::cout << "ancestor_widening_denied=1 invalid_policy_denied=1 child_pid_absent=1 attestation_absent=1\n"; return true;
}
// Only trusted startup configuration may supply an authorized, already connected
// owner channel. Numeric peer credentials are checks, not permission to launch.
template<class T> bool parse_owner_number(std::string_view text, T& value) {
  if (text.empty()) return false;
  const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
  return parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size();
}
int usage() {
  std::cerr << "Usage: secure_sandbox <child-executable> [--fds | --network | --limits | --fail-closed]\n"
               "       secure_sandbox --owner-launch FD OWNER_PID OWNER_UID OWNER_GID\n"
               "       secure_sandbox --owner-serve FD REQUESTER_PID REQUESTER_UID REQUESTER_GID CHILD\n";
  return 2;
}
int owner_launch(int argc, char** argv) {
  int fd = -1;
  OwnerSocketPeer peer{};
  if (argc != 6 || !parse_owner_number(argv[2], fd) || fd < 3 ||
      !parse_owner_number(argv[3], peer.pid) || peer.pid <= 0 ||
      !parse_owner_number(argv[4], peer.uid) || peer.uid == static_cast<uid_t>(-1) ||
      !parse_owner_number(argv[5], peer.gid) || peer.gid == static_cast<gid_t>(-1))
    return usage();
  // No discovery, policy changes, process migration, fallback, or caller-selected
  // workload. The independent policy owner is responsible for enforcement.
  NativeCgroupOwnerSocket adapter(fd, peer, 30s);
  NativeCgroupOwnerLaunch session(adapter);
  const auto result = session.launch();
  if (result.status == OwnerLaunchStatus::completed && result.error == 0) {
    // Owner-reported completion is intentionally not kernel attestation.
    std::cout << "owner_launch=completed\n";
    return 0;
  }
  const char* status = "indeterminate";
  if (result.status == OwnerLaunchStatus::denied) status = "denied";
  else if (result.status == OwnerLaunchStatus::failed) status = "failed";
  fail(std::string("owner launch status=") + status + " errno=" + std::to_string(result.error));
  return 1;
}
// The owner executable is an unprivileged, one-shot demo. Its fixed operation
// is the existing resource-limit check in its own already-authorized singleton.
// A request cannot select a program, arguments, or a cgroup.
class SandboxOwnerOperation final : public OwnerLaunchOperation {
 public:
  explicit SandboxOwnerOperation(std::string child) : child_(std::move(child)) {}
  OwnerLaunchResult execute(std::chrono::steady_clock::time_point deadline) noexcept override {
    if (::geteuid() == 0 || ::getuid() != ::geteuid() || ::getgid() != ::getegid())
      return {OwnerLaunchStatus::denied, EPERM};
    if (std::chrono::steady_clock::now() >= deadline)
      return {OwnerLaunchStatus::failed, ETIMEDOUT};
    try {
      if (!limits(child_, true)) return {OwnerLaunchStatus::indeterminate, EIO};
      if (std::chrono::steady_clock::now() >= deadline)
        return {OwnerLaunchStatus::indeterminate, ETIMEDOUT};
      return {OwnerLaunchStatus::completed, 0};
    } catch (...) {
      return {OwnerLaunchStatus::indeterminate, EIO};
    }
  }
 private:
  const std::string child_;
};
int owner_serve(int argc, char** argv) {
  int fd = -1;
  OwnerSocketPeer peer{};
  if (argc != 7 || !parse_owner_number(argv[2], fd) || fd < 3 ||
      !parse_owner_number(argv[3], peer.pid) || peer.pid <= 0 ||
      !parse_owner_number(argv[4], peer.uid) || peer.uid == static_cast<uid_t>(-1) ||
      !parse_owner_number(argv[5], peer.gid) || peer.gid == static_cast<gid_t>(-1))
    return usage();
  // Startup configuration is trusted, but this demonstration deliberately
  // never serves a different UID/GID or executes a caller-supplied workload.
  if (peer.uid != ::geteuid() || peer.gid != ::getegid()) {
    fail("owner service requester identity not permitted"); return 1;
  }
  std::error_code ec;
  const auto self = fs::canonical("/proc/self/exe", ec);
  if (ec) { fail("owner service executable identity unavailable"); return 1; }
  const auto expected = self.parent_path() / "secure_sandbox_child";
  const auto child = fs::canonical(argv[6], ec);
  if (ec || child != expected || !fs::is_regular_file(child, ec) || ec) {
    fail("owner service requires paired sandbox child"); return 1;
  }
  Fd endpoint(fd); // explicit startup mode owns the inherited endpoint
  if (::fcntl(fd, F_SETFD, FD_CLOEXEC) < 0) {
    fail("owner service descriptor errno=" + std::to_string(errno)); return 1;
  }
  SandboxOwnerOperation operation(child.string());
  NativeCgroupOwnerServer server(fd, peer, operation, 30s);
  const auto result = server.serve_once();
  if (result.status == OwnerLaunchStatus::completed && result.error == 0) {
    std::cout << "owner_service=completed\n"; return 0;
  }
  const char* status = "indeterminate";
  if (result.status == OwnerLaunchStatus::denied) status = "denied";
  else if (result.status == OwnerLaunchStatus::failed) status = "failed";
  fail(std::string("owner service status=") + status + " errno=" + std::to_string(result.error));
  return 1;
}
}
int main(int argc, char** argv) {
  if (argc >= 2 && std::string_view(argv[1]) == "--owner-launch") return owner_launch(argc, argv);
  if (argc >= 2 && std::string_view(argv[1]) == "--owner-serve") return owner_serve(argc, argv);
  if (argc == 2) return seccomp(argv[1]) ? 0 : 1;
  if (argc == 3) {
    const std::string option = argv[2];
    if (option == "--fds") return fds(argv[1]) ? 0 : 1;
    if (option == "--network") return network(argv[1]) ? 0 : 1;
    if (option == "--limits") return limits(argv[1]) ? 0 : 1;
    if (option == "--fail-closed") return fail_closed(argv[1]) ? 0 : 1;
  }
  return usage();
}
