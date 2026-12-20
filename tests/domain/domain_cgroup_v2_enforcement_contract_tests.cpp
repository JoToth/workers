// v0.6.0-preview.7 RED — Linux cgroup v2 kernel resource enforcement.
// Positive tests REQUIRE an actual running child in an OS cgroup with active
// memory/pids limits. "unsupported" is never a positive enforcement PASS.
// All kernel checks inspect the live child's /proc or the cgroupfs state;
// they do not trust a parent's LaunchResult.attestation alone.
#include <catch2/catch_test_macros.hpp>
#include <Workers/runtime/linux_isolation.hpp>
#include <Workers/runtime/domain_capabilities.hpp>
#include <Workers/runtime/supervisor.hpp>

#include <cerrno>
#include <cstdlib>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <signal.h>
#include <string>
#include <sys/wait.h>
#include <sys/syscall.h>
#include <thread>
#include <unistd.h>
#include <vector>

#ifndef KERNEL_PROBE_CHILD_PATH
#error "KERNEL_PROBE_CHILD_PATH must point to the real, independently linked child"
#endif

namespace {
using namespace Workers::runtime;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

DomainHandle running_domain(Supervisor& supervisor) {
  auto domain = supervisor.create_domain(
      supervisor.root(), CapabilitySet::of({Capability::create_domain}));
  REQUIRE(domain.has_value());
  REQUIRE(supervisor.start_domain(*domain));
  return *domain;
}

std::optional<std::string> read_line(const fs::path& path) {
  std::ifstream input(path);
  std::string line;
  if (!std::getline(input, line)) return std::nullopt;
  return line;
}

std::optional<std::string> unified_cgroup(pid_t pid) {
  std::ifstream input("/proc/" + std::to_string(pid) + "/cgroup");
  std::string line;
  while (std::getline(input, line)) {
    if (line.starts_with("0::/")) return line.substr(3);
  }
  return std::nullopt;
}

// On a conventional unified cgroup v2 mount, /proc/<pid>/cgroup gives a
// relative cgroup path. A future GREEN may provide an explicit delegated root
// locator for unusual container cgroup namespaces/mount roots.
fs::path cgroup_dir(const std::string& membership) {
  return fs::path("/sys/fs/cgroup") / fs::path(membership).relative_path();
}

struct ReapChild {
  pid_t pid = -1;
  LinuxIsolation* isolation = nullptr;
  std::optional<DomainHandle> domain;
  ~ReapChild() {
    if (isolation && pid > 0 && domain) {
      (void)isolation->stop(*domain);
      (void)::kill(pid, SIGKILL);
      int status = 0;
      while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    }
  }
};

IsolationPolicy limited(std::uint64_t memory = 64ULL * 1024 * 1024,
                        std::uint64_t processes = 3) {
  IsolationPolicy policy;
  policy.restrict_memory_bytes(memory);
  policy.restrict_process_count(processes);
  return policy;
}


// The externally delegated parent is shared by the runner leaf and Workers
// leaves. No test is allowed to silently treat an undelegated cgroup as PASS.
void configure_test_delegation(LinuxIsolation& isolation) {
  if (const char* root = std::getenv("WORKERS_TEST_DELEGATED_CGROUP_ROOT")) {
    INFO("Delegated cgroup v2 root: " << root);
    REQUIRE(isolation.set_delegated_cgroup_root(root));
    std::string ambiguous_root(root);
    ambiguous_root.push_back('\0');
    ambiguous_root += "not-the-delegated-root";
    REQUIRE_FALSE(isolation.set_delegated_cgroup_root(ambiguous_root));
  }
}

struct RunningCgroup {
  Supervisor supervisor;
  LinuxIsolation isolation{supervisor};
  DomainHandle domain = running_domain(supervisor);
  IsolationPolicy policy;
  LaunchResult launched;
  ReapChild cleanup;

  explicit RunningCgroup(IsolationPolicy request) : policy(std::move(request)) {
    configure_test_delegation(isolation);
    launched = isolation.launch(domain, policy, KERNEL_PROBE_CHILD_PATH, {"hold"});
    cleanup.pid = launched.child_pid.value_or(-1);
    cleanup.isolation = &isolation;
    cleanup.domain = domain;
  }

  void require_enforced() const {
    INFO("A delegated, writable Linux cgroup v2 runner is required for POSITIVE tests; "
         "unsupported/denied is never evidence of successful resource enforcement");
    REQUIRE(launched.status == LaunchStatus::enforced);
    REQUIRE(launched.child_pid.has_value());
    REQUIRE(launched.enforced_restrictions.contains(IsolationRequirement::cgroup_v2));
    REQUIRE(isolation.has_kernel_attestation(domain));
  }

  std::string membership() const {
    require_enforced();
    const auto value = unified_cgroup(*launched.child_pid);
    REQUIRE(value.has_value());
    return *value;
  }
};
}

TEST_CASE("CG-01 memory and process limits explicitly request kernel cgroup v2", "[cgroup-v2][red]") {
  const auto policy = limited();
  REQUIRE(policy.mandatory.contains(IsolationRequirement::cgroup_v2));
  REQUIRE(policy.maximum_memory_bytes == 64ULL * 1024 * 1024);
  REQUIRE(policy.maximum_processes == 3);
}

TEST_CASE("CG-02 mandatory cgroup v2 launches a real child, not an unsupported placeholder", "[cgroup-v2][red]") {
  RunningCgroup fixture{limited()};
  fixture.require_enforced();
}

TEST_CASE("CG-03 child belongs to a distinct delegated kernel cgroup", "[cgroup-v2][red]") {
  RunningCgroup fixture{limited()};
  const auto child = fixture.membership();
  const auto host = unified_cgroup(::getpid());
  REQUIRE(host.has_value());
  REQUIRE(child != *host);
  if (const char* root = std::getenv("WORKERS_TEST_DELEGATED_CGROUP_ROOT")) {
    const fs::path base = fs::weakly_canonical(root);
    const fs::path resolved = fs::weakly_canonical(cgroup_dir(child));
    const auto relative = resolved.lexically_relative(base);
    REQUIRE_FALSE(relative.empty());
    REQUIRE(*relative.begin() != fs::path(".."));
    REQUIRE(resolved != fs::weakly_canonical(cgroup_dir(*host)));
  } else {
    REQUIRE(child.starts_with(*host == "/" ? "/" : *host + "/"));
  }
}

TEST_CASE("CG-04 kernel memory.max equals the requested hard limit", "[cgroup-v2][red]") {
  constexpr std::uint64_t limit = 48ULL * 1024 * 1024;
  RunningCgroup fixture{limited(limit, 3)};
  const auto value = read_line(cgroup_dir(fixture.membership()) / "memory.max");
  REQUIRE(value.has_value());
  REQUIRE(*value == std::to_string(limit));
}

TEST_CASE("CG-05 kernel pids.max equals the requested hard limit", "[cgroup-v2][red]") {
  RunningCgroup fixture{limited(64ULL * 1024 * 1024, 4)};
  const auto value = read_line(cgroup_dir(fixture.membership()) / "pids.max");
  REQUIRE(value.has_value());
  REQUIRE(*value == "4");
}

TEST_CASE("CG-06 kernel cgroup.procs actually contains the launched child", "[cgroup-v2][red]") {
  RunningCgroup fixture{limited()};
  const auto membership = fixture.membership();
  std::ifstream procs(cgroup_dir(membership) / "cgroup.procs");
  REQUIRE(procs.good());
  bool contains_child = false;
  pid_t id = -1;
  while (procs >> id) if (id == *fixture.launched.child_pid) contains_child = true;
  REQUIRE(contains_child);
}

TEST_CASE("CG-07 kernel memory.current is readable in the constrained cgroup", "[cgroup-v2][red]") {
  RunningCgroup fixture{limited()};
  const auto value = read_line(cgroup_dir(fixture.membership()) / "memory.current");
  REQUIRE(value.has_value());
  REQUIRE(*value != "max");
  REQUIRE_FALSE(value->empty());
}

TEST_CASE("CG-08 actual controller configuration is not a logical ResourceLimits counter", "[cgroup-v2][red]") {
  RunningCgroup fixture{limited()};
  const auto path = cgroup_dir(fixture.membership());
  REQUIRE(fs::is_regular_file(path / "memory.max"));
  REQUIRE(fs::is_regular_file(path / "pids.max"));
  REQUIRE(fs::is_regular_file(path / "cgroup.events"));
}

TEST_CASE("CG-09 a stricter nested request cannot widen an ancestor's memory cap", "[cgroup-v2][red]") {
  Supervisor supervisor;
  LinuxIsolation isolation{supervisor};
  const auto ancestor = running_domain(supervisor);
  const auto descendant = supervisor.create_domain(
      ancestor, CapabilitySet::of({Capability::create_domain}));
  REQUIRE(descendant.has_value());
  REQUIRE(supervisor.start_domain(*descendant));
  REQUIRE(isolation.set_policy(ancestor, limited(32ULL * 1024 * 1024, 3)));
  const auto widened = limited(64ULL * 1024 * 1024, 3);
  const auto result = isolation.launch(*descendant, widened, KERNEL_PROBE_CHILD_PATH, {"hold"});
  REQUIRE(result.status == LaunchStatus::denied);
  REQUIRE_FALSE(result.child_pid.has_value());
}

TEST_CASE("CG-10 a descendant must retain ancestor caps in actual cgroup hierarchy", "[cgroup-v2][red]") {
  Supervisor supervisor;
  LinuxIsolation isolation{supervisor};
  const auto ancestor = running_domain(supervisor);
  const auto descendant = supervisor.create_domain(
      ancestor, CapabilitySet::of({Capability::create_domain}));
  REQUIRE(descendant.has_value());
  REQUIRE(supervisor.start_domain(*descendant));
  REQUIRE(isolation.set_policy(ancestor, limited(64ULL * 1024 * 1024, 5)));
  const auto child_policy = limited(32ULL * 1024 * 1024, 3);
  configure_test_delegation(isolation);
  const auto launched = isolation.launch(*descendant, child_policy, KERNEL_PROBE_CHILD_PATH, {"hold"});
  ReapChild cleanup{launched.child_pid.value_or(-1), &isolation, *descendant};
  INFO("Logical narrowing alone does not prove cgroup nesting");
  REQUIRE(launched.status == LaunchStatus::enforced);
  REQUIRE(launched.child_pid.has_value());
  const auto child_path = unified_cgroup(*launched.child_pid);
  REQUIRE(child_path.has_value());
  const auto parent_path = child_path->substr(0, child_path->find_last_of('/'));
  const auto parent_max = read_line(cgroup_dir(parent_path) / "memory.max");
  REQUIRE(parent_max.has_value());
  REQUIRE(*parent_max == std::to_string(64ULL * 1024 * 1024));
}

TEST_CASE("CG-11 stop reaps child and removes its owned cgroup", "[cgroup-v2][red]") {
  Supervisor supervisor;
  LinuxIsolation isolation{supervisor};
  const auto domain = running_domain(supervisor);
  configure_test_delegation(isolation);
  const auto launched = isolation.launch(domain, limited(), KERNEL_PROBE_CHILD_PATH, {"hold"});
  ReapChild cleanup{launched.child_pid.value_or(-1), &isolation, domain};
  INFO("Kernel cgroup must be created and subsequently removed, not merely forgotten");
  REQUIRE(launched.status == LaunchStatus::enforced);
  REQUIRE(launched.child_pid.has_value());
  const auto membership = unified_cgroup(*launched.child_pid);
  REQUIRE(membership.has_value());
  REQUIRE(isolation.stop(domain));
  REQUIRE_FALSE(fs::exists(cgroup_dir(*membership)));
  REQUIRE_FALSE(isolation.has_kernel_attestation(domain));
  cleanup.pid = -1;
}

TEST_CASE("CG-12 invalid zero limits fail closed without spawning", "[cgroup-v2][control]") {
  Supervisor supervisor;
  LinuxIsolation isolation{supervisor};
  const auto domain = running_domain(supervisor);
  IsolationPolicy policy;
  policy.restrict_memory_bytes(0);
  policy.restrict_process_count(0);
  const auto result = isolation.launch(domain, policy, KERNEL_PROBE_CHILD_PATH, {"hold"});
  REQUIRE(result.status == LaunchStatus::denied);
  REQUIRE_FALSE(result.child_pid.has_value());
  REQUIRE_FALSE(isolation.has_kernel_attestation(domain));
}

TEST_CASE("CG-13 cgroup request cannot silently degrade into an unconfined child", "[cgroup-v2][control]") {
  Supervisor supervisor;
  LinuxIsolation isolation{supervisor};
  const auto domain = running_domain(supervisor);
  const auto result = isolation.launch(domain, limited(), "/definitely/nonexistent/cgroup-probe", {});
  REQUIRE(result.status != LaunchStatus::enforced);
  REQUIRE_FALSE(result.child_pid.has_value());
  REQUIRE_FALSE(isolation.has_kernel_attestation(domain));
}

TEST_CASE("CG-14 arbitrary host directory is not an acceptable delegated cgroup root", "[cgroup-v2][control]") {
  Supervisor supervisor;
  LinuxIsolation isolation{supervisor};
  REQUIRE_FALSE(isolation.set_delegated_cgroup_root("/tmp"));
  REQUIRE_FALSE(isolation.set_delegated_cgroup_root("/definitely-not-a-workers-cgroup-root"));
}

TEST_CASE("CG-15 relative delegated cgroup root cannot be configured", "[cgroup-v2][control]") {
  Supervisor supervisor;
  LinuxIsolation isolation{supervisor};
  REQUIRE_FALSE(isolation.set_delegated_cgroup_root("."));
  REQUIRE_FALSE(isolation.set_delegated_cgroup_root("../"));
}

#if defined(WORKERS_CGROUP_COVERAGE_FAULT_CASES)
TEST_CASE("CG-COV cgroup socketpair and release failures clean up without child attestation", "[cgroup-v2][coverage]") {
  for (const std::size_t stage : {24u, 25u}) {
    Supervisor supervisor;
    LinuxIsolation isolation{supervisor};
    const auto domain = running_domain(supervisor);
    configure_test_delegation(isolation);
    isolation.fail_next_setup_after(stage);
    const auto launched = isolation.launch(domain, limited(), KERNEL_PROBE_CHILD_PATH, {"hold"});
    INFO("Cgroup fault stage " << stage << " requires a delegated runner");
    // Both faults occur after successful provisioning. Stage 25 is a
    // release-channel failure after assignment, not missing kernel support.
    REQUIRE(launched.status == LaunchStatus::setup_failed);
    if (stage == 25) REQUIRE(LinuxIsolation::last_kernel_setup_errno() == EIO);
    REQUIRE(launched.enforced_restrictions.empty());
    REQUIRE(launched.inherited_ipc_fds.empty());
    REQUIRE_FALSE(launched.child_pid.has_value());
    REQUIRE_FALSE(isolation.has_kernel_attestation(domain));
  }
}
#endif

TEST_CASE("HARD08 own cgroup widening denied before kernel provisioning", "[cgroup-v2][hardening]") {
  Supervisor s; LinuxIsolation isolation{s}; const auto d = running_domain(s);
  const auto required = limited(32ULL * 1024 * 1024, 2);
  REQUIRE(isolation.set_policy(d, required));
  configure_test_delegation(isolation);
  const auto result = isolation.launch(d, limited(64ULL * 1024 * 1024, 3), KERNEL_PROBE_CHILD_PATH, {"hold"});
  // A denial is independent of cgroup delegation. Unsupported is not enough.
  REQUIRE(result.status == LaunchStatus::denied);
  REQUIRE_FALSE(result.child_pid.has_value());
  REQUIRE(result.enforced_restrictions.empty());
  REQUIRE_FALSE(isolation.has_kernel_attestation(d));
}

TEST_CASE("HARD08 combined namespace seccomp and nested cgroup enforce and retire", "[cgroup-v2][kernel-enforcement][security][hardening][namespace-exec-kernel]") {
  Supervisor s; LinuxIsolation isolation{s};
  const auto parent = running_domain(s);
  const auto d = s.create_domain(parent, CapabilitySet::of({Capability::create_domain}));
  REQUIRE(d.has_value()); REQUIRE(s.start_domain(*d));
  const auto sibling = running_domain(s);
  auto ancestor = limited(64ULL * 1024 * 1024, 5);
  ancestor.deny_network_egress(); ancestor.deny_syscall(SYS_getppid, EPERM);
  auto policy = ancestor;
  policy.restrict_memory_bytes(32ULL * 1024 * 1024); policy.restrict_process_count(3);
  REQUIRE(isolation.set_policy(parent, ancestor)); REQUIRE(isolation.set_policy(*d, policy));
  configure_test_delegation(isolation);
  const auto host_cgroup = unified_cgroup(::getpid()); REQUIRE(host_cgroup.has_value());
  const auto host_net = fs::read_symlink("/proc/self/ns/net").string();
  // An independently linked static probe checks all three protections inside
  // the SAME executing child, and exits only after making those observations.
  const auto probe = isolation.launch(*d, policy, KERNEL_PROBE_CHILD_PATH,
      {"combined-security", host_net, *host_cgroup});
  INFO("Combined probe setup errno: " << LinuxIsolation::last_kernel_setup_errno());
  REQUIRE(probe.status == LaunchStatus::enforced); REQUIRE(probe.child_pid.has_value());
  bool observed = false;
  for (int n = 0; n < 250; ++n) {
    siginfo_t info{};
    REQUIRE(::waitid(P_PID, static_cast<id_t>(*probe.child_pid), &info, WEXITED | WNOWAIT | WNOHANG) == 0);
    if (info.si_pid != 0) { observed = info.si_code == CLD_EXITED && info.si_status == 0; break; }
    std::this_thread::sleep_for(10ms);
  }
  REQUIRE(observed);
  REQUIRE(isolation.stop(*d));
  // Also inspect a live child and its real ancestor/leaf cgroup controller files.
  const auto held = isolation.launch(*d, policy, KERNEL_PROBE_CHILD_PATH, {"hold"});
  INFO("Combined held child setup errno: " << LinuxIsolation::last_kernel_setup_errno());
  REQUIRE(held.status == LaunchStatus::enforced); REQUIRE(held.child_pid.has_value());
  REQUIRE(held.enforced_restrictions.contains(IsolationRequirement::network_namespace));
  REQUIRE(held.enforced_restrictions.contains(IsolationRequirement::seccomp_filter));
  REQUIRE(held.enforced_restrictions.contains(IsolationRequirement::cgroup_v2));
  REQUIRE(isolation.has_kernel_attestation(*d));
  const auto membership = unified_cgroup(*held.child_pid); REQUIRE(membership.has_value());
  REQUIRE(*membership != *host_cgroup);
  const auto leaf = cgroup_dir(*membership); const auto outer = leaf.parent_path();
  REQUIRE(read_line(leaf / "memory.max") == std::to_string(32ULL * 1024 * 1024));
  REQUIRE(read_line(leaf / "pids.max") == "3");
  REQUIRE(read_line(outer / "memory.max") == std::to_string(64ULL * 1024 * 1024));
  REQUIRE(read_line(outer / "pids.max") == "5");
  REQUIRE(isolation.stop(*d));
  REQUIRE(s.stop_domain(parent));
  REQUIRE_FALSE(fs::exists(leaf)); REQUIRE_FALSE(fs::exists(outer));
  REQUIRE_FALSE(isolation.has_kernel_attestation(*d));
  REQUIRE(s.is_domain_live(sibling));
  const auto rejected = isolation.launch(*d, policy, KERNEL_PROBE_CHILD_PATH, {"hold"});
  REQUIRE(rejected.status == LaunchStatus::denied); REQUIRE_FALSE(rejected.child_pid.has_value());
}
