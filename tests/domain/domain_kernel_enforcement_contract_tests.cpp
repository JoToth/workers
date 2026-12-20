// v0.6.0-preview.3 RED — real Linux namespace/seccomp enforcement.
// All positive requirements are STRICT: unsupported != successful sandbox.
// Run on a configured Linux enforcement runner; failures on restricted CI
// machines are an explicit NOT-QUALIFIED result, never an isolation PASS.
#include <catch2/catch_test_macros.hpp>
#include <Workers/runtime/linux_isolation.hpp>
#include <Workers/runtime/domain_capabilities.hpp>
#include <Workers/runtime/supervisor.hpp>

#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <fcntl.h>
#include <netinet/in.h>
#include <optional>
#include <signal.h>
#include <string>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

#ifndef KERNEL_PROBE_CHILD_PATH
#error "KERNEL_PROBE_CHILD_PATH must name the real child probe executable"
#endif

namespace {
using namespace Workers::runtime;
using namespace std::chrono_literals;

DomainHandle running_child(Supervisor& supervisor) {
  const auto child = supervisor.create_domain(supervisor.root(),
      CapabilitySet::of({Capability::create_domain}));
  REQUIRE(child.has_value());
  REQUIRE(supervisor.start_domain(*child));
  return *child;
}

std::string namespace_identity(const char* name) {
  const std::string path = std::string("/proc/self/ns/") + name;
  char buffer[256]{};
  const ssize_t length = ::readlink(path.c_str(), buffer, sizeof(buffer) - 1);
  REQUIRE(length > 0);
  return {buffer, static_cast<std::size_t>(length)};
}

struct ScopedChild {
  std::optional<pid_t> pid;
  ~ScopedChild() {
    if (pid.has_value()) {
      (void)::kill(*pid, SIGKILL);
      int status = 0;
      while (::waitpid(*pid, &status, 0) == -1 && errno == EINTR) {}
    }
  }
  ScopedChild(const ScopedChild&) = delete;
  ScopedChild& operator=(const ScopedChild&) = delete;
  explicit ScopedChild(std::optional<pid_t> p) : pid(p) {}
  bool exits_successfully() {
    if (!pid.has_value()) return false;
    for (int n = 0; n < 250; ++n) {
      int status = 0;
      const pid_t result = ::waitpid(*pid, &status, WNOHANG);
      if (result == *pid) {
        pid.reset();
        return WIFEXITED(status) && WEXITSTATUS(status) == 0;
      }
      if (result < 0 && errno != EINTR) return false;
      std::this_thread::sleep_for(10ms);
    }
    return false;
  }
};

LaunchResult launch_protected(LinuxIsolation& isolation, DomainHandle child,
                              const IsolationPolicy& policy,
                              const std::string& mode,
                              const std::vector<std::string>& args = {}) {
  std::vector<std::string> arguments{mode};
  arguments.insert(arguments.end(), args.begin(), args.end());
  return isolation.launch(child, policy, KERNEL_PROBE_CHILD_PATH, arguments);
}

void demand_child_evidence(const LaunchResult& result,
                           IsolationRequirement requirement) {
  INFO("A supported Linux enforcement runner is REQUIRED for this positive test; "
       "unsupported/denied never counts as successful isolation");
  REQUIRE(result.status == LaunchStatus::enforced);
  REQUIRE(result.child_pid.has_value());
  REQUIRE(result.enforced_restrictions.contains(requirement));
}

template<class P>
bool configure_getppid_denial(P& policy) {
  // Desired GREEN policy extension: explicit, testable syscall deny rule.
  if constexpr (requires(P& p) { p.deny_syscall(SYS_getppid, EPERM); }) {
    policy.deny_syscall(SYS_getppid, EPERM);
    return true;
  }
  return false;
}

struct LoopbackListener {
  int fd = -1;
  std::uint16_t port = 0;
  LoopbackListener() {
    fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    REQUIRE(fd >= 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    REQUIRE(::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
    REQUIRE(::listen(fd, 8) == 0);
    socklen_t size = sizeof(addr);
    REQUIRE(::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &size) == 0);
    port = ntohs(addr.sin_port);
    // A host baseline must be reachable; otherwise connect failure is not evidence.
    int probe = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    REQUIRE(probe >= 0);
    REQUIRE(::connect(probe, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
    ::close(probe);
    int accepted = ::accept(fd, nullptr, nullptr);
    REQUIRE(accepted >= 0);
    ::close(accepted);
  }
  ~LoopbackListener() { if (fd >= 0) ::close(fd); }
  LoopbackListener(const LoopbackListener&) = delete;
  LoopbackListener& operator=(const LoopbackListener&) = delete;
};
}

TEST_CASE("KERN-01 mandatory user namespace is kernel-distinct in real child", "[kernel-enforcement][red]") {
  Supervisor s; LinuxIsolation isolation{s}; const auto d = running_child(s);
  IsolationPolicy policy; policy.require(IsolationRequirement::user_namespace);
  const auto result = launch_protected(isolation, d, policy, "namespace",
      {"user", namespace_identity("user")});
  ScopedChild child{result.child_pid};
  demand_child_evidence(result, IsolationRequirement::user_namespace);
  REQUIRE(child.exits_successfully());
}

TEST_CASE("KERN-01 mandatory mount namespace is kernel-distinct in real child", "[kernel-enforcement][red]") {
  Supervisor s; LinuxIsolation isolation{s}; const auto d = running_child(s);
  IsolationPolicy policy; policy.require(IsolationRequirement::mount_namespace);
  const auto result = launch_protected(isolation, d, policy, "namespace",
      {"mnt", namespace_identity("mnt")});
  ScopedChild child{result.child_pid};
  demand_child_evidence(result, IsolationRequirement::mount_namespace);
  REQUIRE(child.exits_successfully());
}

TEST_CASE("KERN-01 mandatory PID namespace is kernel-distinct in real child", "[kernel-enforcement][red]") {
  Supervisor s; LinuxIsolation isolation{s}; const auto d = running_child(s);
  IsolationPolicy policy; policy.require(IsolationRequirement::pid_namespace);
  const auto result = launch_protected(isolation, d, policy, "namespace",
      {"pid", namespace_identity("pid")});
  ScopedChild child{result.child_pid};
  demand_child_evidence(result, IsolationRequirement::pid_namespace);
  REQUIRE(child.exits_successfully());
}

TEST_CASE("KERN-01 mandatory network namespace is kernel-distinct in real child", "[kernel-enforcement][red]") {
  Supervisor s; LinuxIsolation isolation{s}; const auto d = running_child(s);
  IsolationPolicy policy; policy.require(IsolationRequirement::network_namespace);
  const auto result = launch_protected(isolation, d, policy, "namespace",
      {"net", namespace_identity("net")});
  ScopedChild child{result.child_pid};
  demand_child_evidence(result, IsolationRequirement::network_namespace);
  REQUIRE(child.exits_successfully());
}

TEST_CASE("KERN-02 seccomp filter state must be visible to the executing child", "[kernel-enforcement][red]") {
  Supervisor s; LinuxIsolation isolation{s}; const auto d = running_child(s);
  IsolationPolicy policy; policy.require(IsolationRequirement::seccomp_filter);
  const auto result = launch_protected(isolation, d, policy, "seccomp");
  ScopedChild child{result.child_pid};
  demand_child_evidence(result, IsolationRequirement::seccomp_filter);
  REQUIRE(child.exits_successfully());
}

TEST_CASE("KERN-02 seccomp setup must set no_new_privs in the executing child", "[kernel-enforcement][red]") {
  Supervisor s; LinuxIsolation isolation{s}; const auto d = running_child(s);
  IsolationPolicy policy; policy.require(IsolationRequirement::seccomp_filter);
  const auto result = launch_protected(isolation, d, policy, "no-new-privs");
  ScopedChild child{result.child_pid};
  demand_child_evidence(result, IsolationRequirement::seccomp_filter);
  REQUIRE(child.exits_successfully());
}

TEST_CASE("KERN-02 actual seccomp deny rule blocks a chosen syscall with EPERM", "[kernel-enforcement][red]") {
  Supervisor s; LinuxIsolation isolation{s}; const auto d = running_child(s);
  IsolationPolicy policy; policy.require(IsolationRequirement::seccomp_filter);
  REQUIRE(configure_getppid_denial(policy));
  const auto result = launch_protected(isolation, d, policy, "deny-getppid");
  ScopedChild child{result.child_pid};
  demand_child_evidence(result, IsolationRequirement::seccomp_filter);
  REQUIRE(child.exits_successfully());
}

TEST_CASE("KERN-03 forbidden host file is actually inaccessible inside mount boundary", "[kernel-enforcement][red]") {
  Supervisor s; LinuxIsolation isolation{s}; const auto d = running_child(s);
  IsolationPolicy policy; policy.require(IsolationRequirement::mount_namespace);
  policy.forbid_host_path("/etc/passwd");
  REQUIRE(::access("/etc/passwd", R_OK) == 0); // host precondition
  const auto result = launch_protected(isolation, d, policy, "forbidden-file", {"/etc/passwd"});
  ScopedChild child{result.child_pid};
  demand_child_evidence(result, IsolationRequirement::mount_namespace);
  REQUIRE(child.exits_successfully());
}

TEST_CASE("KERN-03 network namespace denies access to reachable host loopback listener", "[kernel-enforcement][red]") {
  LoopbackListener listener;
  Supervisor s; LinuxIsolation isolation{s}; const auto d = running_child(s);
  IsolationPolicy policy; policy.deny_network_egress();
  const auto result = launch_protected(isolation, d, policy, "network-loopback",
      {std::to_string(listener.port)});
  ScopedChild child{result.child_pid};
  demand_child_evidence(result, IsolationRequirement::network_namespace);
  REQUIRE(child.exits_successfully());
}

TEST_CASE("KERN-03 inherited nonstandard descriptor is closed in actual child", "[kernel-enforcement][red]") {
  const int fd = ::open("/dev/null", O_RDONLY); REQUIRE(fd >= 0);
  const int inherited = ::fcntl(fd, F_DUPFD, 90);
  ::close(fd);
  REQUIRE(inherited >= 90);
  // F_DUPFD intentionally does not set CLOEXEC: a true inheritance test.
  Supervisor s; LinuxIsolation isolation{s}; const auto d = running_child(s);
  IsolationPolicy policy; policy.require(IsolationRequirement::close_inherited_fds);
  const auto result = launch_protected(isolation, d, policy, "fd-closed",
      {std::to_string(inherited)});
  ScopedChild child{result.child_pid};
  ::close(inherited);
  demand_child_evidence(result, IsolationRequirement::close_inherited_fds);
  REQUIRE(child.exits_successfully());
}

TEST_CASE("KERN-04 partial setup failure never publishes child PID or attestation", "[kernel-enforcement][red]") {
  Supervisor s; LinuxIsolation isolation{s}; const auto d = running_child(s);
  IsolationPolicy policy; policy.require(IsolationRequirement::mount_namespace);
  policy.require(IsolationRequirement::seccomp_filter);
  isolation.fail_next_setup_after(1);
  const auto result = launch_protected(isolation, d, policy, "seccomp");
  REQUIRE(result.status == LaunchStatus::setup_failed);
  REQUIRE_FALSE(result.child_pid.has_value());
  REQUIRE_FALSE(isolation.has_kernel_attestation(d));
}

TEST_CASE("KERN-04 stop reaps running kernel-protected child and prevents stale attestation", "[kernel-enforcement][red]") {
  Supervisor s; LinuxIsolation isolation{s}; const auto d = running_child(s);
  IsolationPolicy policy; policy.require(IsolationRequirement::seccomp_filter);
  const auto result = launch_protected(isolation, d, policy, "hold");
  ScopedChild child{result.child_pid};
  demand_child_evidence(result, IsolationRequirement::seccomp_filter);
  REQUIRE(isolation.stop(d));
  REQUIRE_FALSE(isolation.has_kernel_attestation(d));
  int status = 0;
  errno = 0;
  REQUIRE(::waitpid(*result.child_pid, &status, WNOHANG) == -1);
  REQUIRE(errno == ECHILD);
  child.pid.reset();
}

// Genuine fail-closed transaction regressions, plus deterministic coverage of
// normally rare kernel setup failures. A fault never publishes a PID.
TEST_CASE("KERN-05 setup failures at every ownership transition leave no child", "[kernel-enforcement][fault]") {
  using namespace Workers::runtime;
  Supervisor s;
  LinuxIsolation isolation{s};
  const auto domain = running_child(s);
  IsolationPolicy policy;
  policy.require(IsolationRequirement::pid_namespace);
  policy.require(IsolationRequirement::seccomp_filter);
  for (std::size_t stage = 2; stage <= 9; ++stage) {
    isolation.fail_next_setup_after(stage);
    const auto result = launch_protected(isolation, domain, policy, "hold");
    REQUIRE(result.status != LaunchStatus::enforced);
    REQUIRE_FALSE(result.child_pid.has_value());
    REQUIRE_FALSE(isolation.has_kernel_attestation(domain));
    REQUIRE_FALSE(isolation.stop(domain));
  }
  const auto healthy = launch_protected(isolation, domain, policy, "seccomp");
  ScopedChild child{healthy.child_pid};
  demand_child_evidence(healthy, IsolationRequirement::seccomp_filter);
  REQUIRE(child.exits_successfully());
  REQUIRE(isolation.stop(domain));
}

TEST_CASE("KERN-05 invalid executable and denied execve never publish attestation", "[kernel-enforcement][fault]") {
  using namespace Workers::runtime;
  Supervisor s;
  LinuxIsolation isolation{s};
  const auto domain = running_child(s);
  IsolationPolicy policy;
  policy.require(IsolationRequirement::seccomp_filter);
  const auto missing = isolation.launch(domain, policy, "/nonexistent-workers-kernel-probe-888", {});
  REQUIRE(missing.status == LaunchStatus::setup_failed);
  REQUIRE_FALSE(missing.child_pid.has_value());
  REQUIRE_FALSE(isolation.has_kernel_attestation(domain));
  IsolationPolicy prohibit_exec = policy;
  prohibit_exec.deny_syscall(SYS_execve, EPERM);
  const auto blocked = launch_protected(isolation, domain, prohibit_exec, "seccomp");
  REQUIRE(blocked.status != LaunchStatus::enforced);
  REQUIRE_FALSE(blocked.child_pid.has_value());
}

TEST_CASE("KERN-05 contradictory seccomp and descriptor policy fails closed", "[kernel-enforcement][fault]") {
  using namespace Workers::runtime;
  Supervisor s;
  LinuxIsolation isolation{s};
  const auto domain = running_child(s);
  IsolationPolicy policy;
  policy.require(IsolationRequirement::close_inherited_fds);
#ifdef SYS_close_range
  policy.deny_syscall(SYS_close_range, EPERM);
  const auto result = launch_protected(isolation, domain, policy, "fd-closed", {"92"});
  REQUIRE(result.status != LaunchStatus::enforced);
  REQUIRE_FALSE(result.child_pid.has_value());
#else
  (void)policy;
#endif
  IsolationPolicy bad;
  bad.deny_syscall(SYS_getppid, -1);
  REQUIRE(isolation.launch(domain, bad, KERNEL_PROBE_CHILD_PATH, {}).status == LaunchStatus::denied);
}

TEST_CASE("KERN-05 live PID identity, external reap and duplicate ownership", "[kernel-enforcement][lifecycle]") {
  using namespace Workers::runtime;
  Supervisor s;
  LinuxIsolation isolation{s};
  const auto a = running_child(s);
  const auto b = running_child(s);
  IsolationPolicy policy;
  policy.require(IsolationRequirement::seccomp_filter);
  const auto running = launch_protected(isolation, a, policy, "hold");
  ScopedChild child{running.child_pid};
  demand_child_evidence(running, IsolationRequirement::seccomp_filter);
  REQUIRE(isolation.has_kernel_attestation(a));
  REQUIRE_FALSE(isolation.has_kernel_attestation(b));
  REQUIRE(isolation.launch(a, policy, KERNEL_PROBE_CHILD_PATH, {"seccomp"}).status == LaunchStatus::denied);
  REQUIRE(isolation.stop(a));
  REQUIRE_FALSE(isolation.has_kernel_attestation(a));
  child.pid.reset();
  REQUIRE_FALSE(isolation.stop(a));
  const auto fast = launch_protected(isolation, a, policy, "seccomp");
  ScopedChild finished{fast.child_pid};
  demand_child_evidence(fast, IsolationRequirement::seccomp_filter);
  REQUIRE(finished.exits_successfully());
  REQUIRE_FALSE(isolation.has_kernel_attestation(a));
  REQUIRE(isolation.stop(a));
}

TEST_CASE("KERN-05 unsupported filesystem masking never attests kernel isolation", "[kernel-enforcement][fault]") {
  using namespace Workers::runtime;
  Supervisor s;
  LinuxIsolation isolation{s};
  const auto domain = running_child(s);
  IsolationPolicy policy;
  policy.forbid_host_path("/proc/self/root");
  const auto result = launch_protected(isolation, domain, policy, "seccomp");
  REQUIRE(result.status != LaunchStatus::enforced);
  REQUIRE_FALSE(result.child_pid.has_value());
}

TEST_CASE("KERN-05 namespace child cannot reacquire privileged mount capabilities", "[kernel-enforcement][security]") {
  using namespace Workers::runtime;
  Supervisor s;
  LinuxIsolation isolation{s};
  const auto domain = running_child(s);
  IsolationPolicy policy;
  policy.require(IsolationRequirement::mount_namespace);
  const auto result = launch_protected(isolation, domain, policy, "dropped-capabilities");
  ScopedChild child{result.child_pid};
  demand_child_evidence(result, IsolationRequirement::mount_namespace);
  REQUIRE(child.exits_successfully());
}

TEST_CASE("KERN-05 seccomp architecture check rejects x32 syscall escape", "[kernel-enforcement][security]") {
  using namespace Workers::runtime;
  Supervisor s;
  LinuxIsolation isolation{s};
  const auto domain = running_child(s);
  IsolationPolicy policy;
  policy.deny_syscall(SYS_getppid, EPERM);
  const auto result = launch_protected(isolation, domain, policy, "deny-x32");
  ScopedChild child{result.child_pid};
  demand_child_evidence(result, IsolationRequirement::seccomp_filter);
  REQUIRE(child.exits_successfully());
}

TEST_CASE("KERN-05 seccomp cannot hide failed exec by blocking error reporting", "[kernel-enforcement][security]") {
  using namespace Workers::runtime;
  Supervisor s;
  LinuxIsolation isolation{s};
  const auto domain = running_child(s);
  IsolationPolicy policy;
#ifdef SYS_sendto
  policy.deny_syscall(SYS_sendto, EPERM);
  const auto result = isolation.launch(domain, policy, "/nonexistent-workers-exec-777", {});
  REQUIRE(result.status != LaunchStatus::enforced);
  REQUIRE_FALSE(result.child_pid.has_value());
  REQUIRE_FALSE(isolation.has_kernel_attestation(domain));
#else
  (void)policy;
#endif
}

TEST_CASE("KERN-05 every protected launch closes inherited host descriptors", "[kernel-enforcement][security]") {
  const int original = ::open("/dev/null", O_RDONLY);
  REQUIRE(original >= 0);
  const int inherited = ::fcntl(original, F_DUPFD, 90);
  ::close(original);
  REQUIRE(inherited >= 90);
  using namespace Workers::runtime;
  Supervisor s;
  LinuxIsolation isolation{s};
  const auto domain = running_child(s);
  IsolationPolicy policy;
  policy.require(IsolationRequirement::seccomp_filter); // no explicit FD policy
  const auto result = launch_protected(isolation, domain, policy, "fd-closed",
      {std::to_string(inherited)});
  ScopedChild child{result.child_pid};
  ::close(inherited);
  demand_child_evidence(result, IsolationRequirement::close_inherited_fds);
  REQUIRE(child.exits_successfully());
}

TEST_CASE("KERN-05 live child prevents silent policy changes on its ancestor", "[kernel-enforcement][security]") {
  using namespace Workers::runtime;
  Supervisor s;
  LinuxIsolation isolation{s};
  const auto parent = running_child(s);
  const auto child_domain = s.create_domain(parent,
      CapabilitySet::of({Capability::create_domain}));
  REQUIRE(child_domain.has_value());
  REQUIRE(s.start_domain(*child_domain));
  IsolationPolicy policy;
  policy.require(IsolationRequirement::seccomp_filter);
  REQUIRE(isolation.set_policy(parent, policy));
  const auto launched = launch_protected(isolation, *child_domain, policy, "hold");
  ScopedChild child{launched.child_pid};
  demand_child_evidence(launched, IsolationRequirement::seccomp_filter);
  IsolationPolicy tighter = policy;
  tighter.deny_syscall(SYS_getppid, EPERM);
  REQUIRE_FALSE(isolation.set_policy(parent, tighter));
  REQUIRE(isolation.stop(*child_domain));
  child.pid.reset();
  REQUIRE(isolation.set_policy(parent, tighter));
}

// v0.9 Slice 08: exercise real kernel policy, not only LaunchResult metadata.
TEST_CASE("HARD08 own registered seccomp rule survives direct launch", "[kernel-enforcement][security][hardening]") {
  Supervisor s; LinuxIsolation isolation{s}; const auto d = running_child(s);
  IsolationPolicy required; required.deny_syscall(SYS_getppid, EPERM);
  REQUIRE(isolation.set_policy(d, required));
  const auto baseline = launch_protected(isolation, d, required, "deny-getppid");
  demand_child_evidence(baseline, IsolationRequirement::seccomp_filter);
  bool observed = false;
  for (int n = 0; n < 250; ++n) {
    siginfo_t info{};
    REQUIRE(::waitid(P_PID, static_cast<id_t>(*baseline.child_pid), &info, WEXITED | WNOWAIT | WNOHANG) == 0);
    if (info.si_pid != 0) { observed = info.si_code == CLD_EXITED && info.si_status == 0; break; }
    std::this_thread::sleep_for(10ms);
  }
  REQUIRE(observed);
  REQUIRE(isolation.stop(d));
  IsolationPolicy weaker; weaker.require(IsolationRequirement::seccomp_filter);
  // LinuxIsolation owns any mistakenly launched child; unwind reaps it.
  const auto rejected = launch_protected(isolation, d, weaker, "hold");
  REQUIRE(rejected.status == LaunchStatus::denied);
  REQUIRE_FALSE(rejected.child_pid.has_value());
  REQUIRE(rejected.enforced_restrictions.empty());
  REQUIRE_FALSE(isolation.has_kernel_attestation(d));
}

TEST_CASE("HARD08 own registered cgroup policy cannot degrade to seccomp only", "[kernel-enforcement][security][hardening]") {
  Supervisor s; LinuxIsolation isolation{s}; const auto d = running_child(s);
  IsolationPolicy required; required.restrict_process_count(2);
  required.deny_syscall(SYS_getppid, EPERM);
  REQUIRE(isolation.set_policy(d, required));
  IsolationPolicy weaker; weaker.deny_syscall(SYS_getppid, EPERM);
  const auto rejected = launch_protected(isolation, d, weaker, "hold");
  REQUIRE(rejected.status == LaunchStatus::denied);
  REQUIRE_FALSE(rejected.child_pid.has_value());
  REQUIRE(rejected.enforced_restrictions.empty());
  REQUIRE_FALSE(isolation.has_kernel_attestation(d));
}

TEST_CASE("HARD08 explicit kernel retirement and supervisor stop preserve sibling", "[kernel-enforcement][security][hardening]") {
  Supervisor s; LinuxIsolation isolation{s};
  const auto parent = running_child(s);
  const auto d = s.create_domain(parent, CapabilitySet::of({Capability::create_domain}));
  REQUIRE(d.has_value()); REQUIRE(s.start_domain(*d));
  const auto sibling = running_child(s);
  IsolationPolicy policy; policy.deny_syscall(SYS_getppid, EPERM);
  REQUIRE(isolation.set_policy(parent, policy));
  const auto a = launch_protected(isolation, *d, policy, "hold");
  const auto b = launch_protected(isolation, sibling, policy, "hold");
  demand_child_evidence(a, IsolationRequirement::seccomp_filter);
  demand_child_evidence(b, IsolationRequirement::seccomp_filter);
  REQUIRE(isolation.has_kernel_attestation(*d));
  REQUIRE(isolation.has_kernel_attestation(sibling));
  // Explicit host orchestration: physical stop before logical invalidation.
  REQUIRE(isolation.stop(*d));
  REQUIRE(s.stop_domain(parent));
  int status{}; errno = 0;
  REQUIRE(::waitpid(*a.child_pid, &status, WNOHANG) == -1);
  REQUIRE(errno == ECHILD);
  REQUIRE_FALSE(isolation.has_kernel_attestation(*d));
  const auto refused = launch_protected(isolation, *d, policy, "hold");
  REQUIRE(refused.status == LaunchStatus::denied);
  REQUIRE_FALSE(refused.child_pid.has_value());
  REQUIRE(isolation.has_kernel_attestation(sibling));
  REQUIRE(isolation.stop(sibling));
}
