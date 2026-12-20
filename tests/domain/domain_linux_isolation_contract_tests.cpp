// v0.6.0-preview.1 — Linux isolation enforcement RED contract.
// The v0.5.0 logical capabilities and process-kind intent are NOT sandboxing.
// These cases must not turn missing kernel protection into a successful launch.
// Actual kernel-denial evidence is a mandatory later GREEN acceptance gate.
#include <catch2/catch_test_macros.hpp>
#include <Workers/runtime/supervisor.hpp>
#include <Workers/runtime/domain_resources.hpp>
#include <Workers/runtime/domain_capabilities.hpp>

#include <cstddef>
#include <cerrno>
#include <sys/syscall.h>
#include <cstdint>
#include <string>
#include <vector>
#include <atomic>
#include <thread>

#if __has_include(<Workers/runtime/linux_isolation.hpp>)
#include <Workers/runtime/linux_isolation.hpp>
#define WORKERS_LINUX_ISOLATION_AVAILABLE 1
#else
#define WORKERS_LINUX_ISOLATION_AVAILABLE 0
#endif

#if WORKERS_LINUX_ISOLATION_AVAILABLE
namespace {
using namespace Workers::runtime;

// Proposed GREEN API contract. A typed request is deliberately distinct from
// logical CapabilitySet, ExecutionKind and BackendState. The kernel evidence
// and real-child negative tests MUST exist before any assurance is claimed.
//
// IsolationRequirement: user_namespace, mount_namespace, pid_namespace,
//   network_namespace, seccomp_filter, close_inherited_fds, cgroup_v2.
// IsolationPolicy::require(IsolationRequirement),
// IsolationPolicy::forbid_host_path(std::string),
// IsolationPolicy::deny_network_egress(),
// IsolationPolicy::restrict_process_count(std::uint64_t),
// IsolationPolicy::restrict_memory_bytes(std::uint64_t).
// LinuxIsolation::probe(IsolationRequirement) -> FeatureAvailability
//   (available, unavailable, permission_denied).
// LinuxIsolation::validate(parent, child, policy) -> PolicyDecision
//   (allowed, denied, unsupported).
// LinuxIsolation::launch(child, policy, executable, arguments) -> LaunchResult
//   containing status, child_pid and enforced_restrictions, if successful.
// LinuxIsolation::stop(child) -> bool.
// LaunchStatus: enforced, denied, unsupported, setup_failed.
// A missing mandatory restriction may NEVER return enforced or child_pid.

CapabilitySet grant() { return CapabilitySet::of({Capability::create_domain}); }

DomainHandle child_of(Supervisor& s, DomainHandle parent) {
  auto child = s.create_domain(parent, grant());
  REQUIRE(child.has_value());
  REQUIRE(s.start_domain(*child));
  return *child;
}

} // namespace

TEST_CASE("SEC-01 trusted host execution is not a sandbox attestation", "[isolation][red]") {
  Supervisor s;
  LinuxIsolation isolation{s};
  IsolationPolicy empty;
  const auto root = s.root();
  REQUIRE(isolation.validate(root, root, empty) == PolicyDecision::allowed);
  REQUIRE_FALSE(isolation.has_kernel_attestation(root));
}

TEST_CASE("SEC-02 unknown mandatory restriction is rejected without spawning", "[isolation][red]") {
  Supervisor s;
  LinuxIsolation isolation{s};
  auto child = child_of(s, s.root());
  IsolationPolicy policy;
  policy.require(static_cast<IsolationRequirement>(0x7fff));
  const auto launched = isolation.launch(child, policy, "/bin/true", {});
  REQUIRE(launched.status != LaunchStatus::enforced);
  REQUIRE_FALSE(launched.child_pid.has_value());
}

TEST_CASE("SEC-02 unavailable mandatory namespace fails closed", "[isolation][red]") {
  Supervisor s;
  LinuxIsolation isolation{s};
  auto child = child_of(s, s.root());
  IsolationPolicy policy;
  policy.require(IsolationRequirement::user_namespace);
  const auto availability = isolation.probe(IsolationRequirement::user_namespace);
  const auto launched = isolation.launch(child, policy, "/bin/true", {});
  if (launched.status == LaunchStatus::enforced) {
    REQUIRE(launched.enforced_restrictions.contains(IsolationRequirement::user_namespace));
    REQUIRE(launched.child_pid.has_value());
    REQUIRE(isolation.stop(child));
  } else {
    (void)availability; // An advisory probe is not a kernel authorization.
    REQUIRE_FALSE(launched.child_pid.has_value());
  }
}

TEST_CASE("SEC-02 seccomp mandatory policy cannot degrade silently", "[isolation][red]") {
  Supervisor s;
  LinuxIsolation isolation{s};
  auto child = child_of(s, s.root());
  IsolationPolicy policy;
  policy.require(IsolationRequirement::seccomp_filter);
  const auto launched = isolation.launch(child, policy, "/bin/true", {});
  if (launched.status == LaunchStatus::enforced) {
    REQUIRE(launched.enforced_restrictions.contains(IsolationRequirement::seccomp_filter));
    REQUIRE(launched.child_pid.has_value());
    REQUIRE(isolation.stop(child));
  } else {
    REQUIRE_FALSE(launched.child_pid.has_value());
  }
}

TEST_CASE("POL-02 policy preflight rejects child's attempt to widen parent protections", "[isolation][red]") {
  Supervisor s;
  LinuxIsolation isolation{s};
  auto parent = child_of(s, s.root());
  auto child = child_of(s, parent);
  IsolationPolicy parent_policy;
  parent_policy.require(IsolationRequirement::network_namespace);
  REQUIRE(isolation.set_policy(parent, parent_policy));
  IsolationPolicy weaker_child;
  REQUIRE(isolation.validate(parent, child, weaker_child) == PolicyDecision::denied);
}

TEST_CASE("POL-02 partial setup failure cannot publish an isolated child", "[isolation][red]") {
  Supervisor s;
  LinuxIsolation isolation{s};
  auto child = child_of(s, s.root());
  IsolationPolicy policy;
  policy.require(IsolationRequirement::mount_namespace);
  policy.require(IsolationRequirement::seccomp_filter);
  isolation.fail_next_setup_after(1); // test-only deterministic fault injection
  const auto launched = isolation.launch(child, policy, "/bin/true", {});
  REQUIRE(launched.status == LaunchStatus::setup_failed);
  REQUIRE_FALSE(launched.child_pid.has_value());
  REQUIRE_FALSE(isolation.has_kernel_attestation(child));
}

TEST_CASE("SEC-01 forbidden host path needs mount-boundary enforcement", "[isolation][red]") {
  Supervisor s;
  LinuxIsolation isolation{s};
  auto child = child_of(s, s.root());
  IsolationPolicy policy;
  policy.require(IsolationRequirement::mount_namespace);
  policy.forbid_host_path("/proc/self/root");
  const auto launched = isolation.launch(child, policy, "/bin/true", {});
  if (launched.status == LaunchStatus::enforced) {
    REQUIRE(launched.enforced_restrictions.contains(IsolationRequirement::mount_namespace));
    REQUIRE(launched.child_pid.has_value());
    REQUIRE(isolation.stop(child));
  } else {
    REQUIRE_FALSE(launched.child_pid.has_value());
  }
}

TEST_CASE("SEC-01 network egress deny requires kernel restriction", "[isolation][red]") {
  Supervisor s;
  LinuxIsolation isolation{s};
  auto child = child_of(s, s.root());
  IsolationPolicy policy;
  policy.deny_network_egress();
  const auto launched = isolation.launch(child, policy, "/bin/true", {});
  if (launched.status == LaunchStatus::enforced) {
    REQUIRE(launched.enforced_restrictions.contains(IsolationRequirement::network_namespace));
    REQUIRE(launched.child_pid.has_value());
    REQUIRE(isolation.stop(child));
  } else {
    REQUIRE_FALSE(launched.child_pid.has_value());
  }
}

TEST_CASE("SEC-01 disallow inherited descriptors without explicit close guarantee", "[isolation][red]") {
  Supervisor s;
  LinuxIsolation isolation{s};
  auto child = child_of(s, s.root());
  IsolationPolicy policy;
  policy.require(IsolationRequirement::close_inherited_fds);
  const auto launched = isolation.launch(child, policy, "/bin/true", {});
  if (launched.status == LaunchStatus::enforced) {
    REQUIRE(launched.enforced_restrictions.contains(IsolationRequirement::close_inherited_fds));
    REQUIRE(launched.child_pid.has_value());
    REQUIRE(isolation.stop(child));
  } else {
    REQUIRE_FALSE(launched.child_pid.has_value());
  }
}

TEST_CASE("RES-02 cgroup hard memory and process limits are not logical counters", "[isolation][red]") {
  Supervisor s;
  LinuxIsolation isolation{s};
  auto child = child_of(s, s.root());
  IsolationPolicy policy;
  policy.require(IsolationRequirement::cgroup_v2);
  policy.restrict_memory_bytes(1024 * 1024);
  policy.restrict_process_count(2);
  const auto launched = isolation.launch(child, policy, "/bin/true", {});
  if (launched.status == LaunchStatus::enforced) {
    REQUIRE(launched.enforced_restrictions.contains(IsolationRequirement::cgroup_v2));
    REQUIRE(launched.child_pid.has_value());
    REQUIRE(isolation.stop(child));
  } else {
    REQUIRE_FALSE(launched.child_pid.has_value());
  }
}

TEST_CASE("SEC-02 foreign or stopped domain cannot launch protected child", "[isolation][red]") {
  Supervisor s, foreign;
  LinuxIsolation isolation{s};
  auto child = child_of(s, s.root());
  IsolationPolicy policy;
  policy.require(IsolationRequirement::user_namespace);
  auto other_child = child_of(foreign, foreign.root());
  auto denied = isolation.launch(other_child, policy, "/bin/true", {});
  REQUIRE(denied.status != LaunchStatus::enforced);
  REQUIRE_FALSE(denied.child_pid.has_value());
  REQUIRE(s.stop_domain(child));
  denied = isolation.launch(child, policy, "/bin/true", {});
  REQUIRE(denied.status != LaunchStatus::enforced);
  REQUIRE_FALSE(denied.child_pid.has_value());
}

TEST_CASE("POL-03 nested sandbox cannot bypass parent policy using direct launch", "[isolation][red]") {
  Supervisor s;
  LinuxIsolation isolation{s};
  auto parent = child_of(s, s.root());
  auto grandchild = child_of(s, parent);
  IsolationPolicy parent_policy;
  parent_policy.require(IsolationRequirement::seccomp_filter);
  REQUIRE(isolation.set_policy(parent, parent_policy));
  IsolationPolicy naked;
  const auto result = isolation.launch(grandchild, naked, "/bin/true", {});
  REQUIRE(result.status != LaunchStatus::enforced);
  REQUIRE_FALSE(result.child_pid.has_value());
}

#else

// Only the isolation API is missing in v0.5.0. These are *intentional* RED
// assertions; all old regression groups must continue to pass unmodified.
#define ISOLATION_RED(name, reason) TEST_CASE(name, "[isolation][red]") { FAIL(reason); }
ISOLATION_RED("SEC-01 trusted host execution is not a sandbox attestation", "RED SEC-01: kernel-enforced isolation identity and evidence are missing")
ISOLATION_RED("SEC-02 unknown mandatory restriction is rejected without spawning", "RED SEC-02: mandatory unknown restrictions cannot fail closed")
ISOLATION_RED("SEC-02 unavailable mandatory namespace fails closed", "RED SEC-02: unsupported namespace admission and no-spawn evidence are missing")
ISOLATION_RED("SEC-02 seccomp mandatory policy cannot degrade silently", "RED SEC-02: mandatory seccomp enforcement is absent")
ISOLATION_RED("POL-02 policy preflight rejects child's attempt to widen parent protections", "RED POL-02: ancestor-bounded OS protection policy is absent")
ISOLATION_RED("POL-02 partial setup failure cannot publish an isolated child", "RED POL-02: transactional OS setup and rollback are absent")
ISOLATION_RED("SEC-01 forbidden host path needs mount-boundary enforcement", "RED SEC-01: host filesystem isolation is absent")
ISOLATION_RED("SEC-01 network egress deny requires kernel restriction", "RED SEC-01: kernel network egress protection is absent")
ISOLATION_RED("SEC-01 disallow inherited descriptors without explicit close guarantee", "RED SEC-01: inherited descriptor confinement is unverified")
ISOLATION_RED("RES-02 cgroup hard memory and process limits are not logical counters", "RED RES-02: real cgroup v2 resource enforcement is absent")
ISOLATION_RED("SEC-02 foreign or stopped domain cannot launch protected child", "RED SEC-02: lifecycle-bound sandbox launch admission is absent")
ISOLATION_RED("POL-03 nested sandbox cannot bypass parent policy using direct launch", "RED POL-03: nested mandatory policy cannot be broker-authorized")
#undef ISOLATION_RED
#endif

#if WORKERS_LINUX_ISOLATION_AVAILABLE
// Preview.2 preflight-only GREEN regressions. These are NOT sandbox proof tests.
TEST_CASE("PRE-01 kernel-interface visibility does not imply usable sandbox", "[isolation][preflight]") {
  Supervisor s;
  LinuxIsolation isolation{s};
  for (const auto requirement : {IsolationRequirement::user_namespace,
                                  IsolationRequirement::mount_namespace,
                                  IsolationRequirement::pid_namespace,
                                  IsolationRequirement::network_namespace,
                                  IsolationRequirement::seccomp_filter,
                                  IsolationRequirement::close_inherited_fds,
                                  IsolationRequirement::cgroup_v2}) {
    (void)isolation.kernel_interface_visible(requirement);
    REQUIRE(isolation.probe(requirement) != FeatureAvailability::available);
  }
  REQUIRE_FALSE(isolation.kernel_interface_visible(static_cast<IsolationRequirement>(0x7fff)));
  REQUIRE(isolation.probe(static_cast<IsolationRequirement>(0x7fff)) != FeatureAvailability::available);
}

TEST_CASE("PRE-02 no policy, mandatory restriction, or invalid request can start a child", "[isolation][preflight]") {
  Supervisor s;
  LinuxIsolation isolation{s};
  auto child = child_of(s, s.root());
  IsolationPolicy empty;
  const auto unprotected = isolation.launch(child, empty, "/bin/true", {});
  REQUIRE(unprotected.status == LaunchStatus::unsupported);
  REQUIRE_FALSE(unprotected.child_pid.has_value());
  REQUIRE_FALSE(isolation.stop(child));
  REQUIRE_FALSE(isolation.has_kernel_attestation(child));
  IsolationPolicy unknown;
  unknown.require(static_cast<IsolationRequirement>(0x7fff));
  REQUIRE(isolation.validate(s.root(), child, unknown) == PolicyDecision::denied);
  REQUIRE_FALSE(isolation.set_policy(child, unknown));
  REQUIRE(isolation.launch(child, unknown, "/bin/true", {}).status == LaunchStatus::denied);
}

TEST_CASE("PRE-03 invalid limits and invalid filesystem policies fail closed", "[isolation][preflight]") {
  Supervisor s;
  LinuxIsolation isolation{s};
  auto child = child_of(s, s.root());
  IsolationPolicy policy;
  policy.restrict_memory_bytes(0);
  REQUIRE(isolation.launch(child, policy, "/bin/true", {}).status == LaunchStatus::denied);
  policy = {};
  policy.restrict_process_count(0);
  REQUIRE(isolation.launch(child, policy, "/bin/true", {}).status == LaunchStatus::denied);
  policy = {};
  policy.forbid_host_path("relative/secret");
  REQUIRE_FALSE(isolation.set_policy(child, policy));
  policy = {};
  policy.forbid_host_path("");
  REQUIRE(isolation.validate(s.root(), child, policy) == PolicyDecision::denied);
  policy = {};
  policy.network_egress_denied = true;
  REQUIRE(isolation.validate(s.root(), child, policy) == PolicyDecision::denied);
  policy = {};
  policy.forbidden_host_paths.insert("/sensitive");
  REQUIRE(isolation.validate(s.root(), child, policy) == PolicyDecision::denied);
  policy = {};
  policy.maximum_memory_bytes = 100;
  REQUIRE(isolation.validate(s.root(), child, policy) == PolicyDecision::denied);
}

TEST_CASE("PRE-04 ancestor protection cannot be weakened or widened after registration", "[isolation][preflight]") {
  Supervisor s;
  LinuxIsolation isolation{s};
  auto parent = child_of(s, s.root());
  auto child = child_of(s, parent);
  IsolationPolicy required;
  required.require(IsolationRequirement::seccomp_filter);
  required.forbid_host_path("/secret");
  required.deny_network_egress();
  required.restrict_memory_bytes(1024);
  required.restrict_process_count(8);
  REQUIRE(isolation.set_policy(parent, required));
  REQUIRE_FALSE(isolation.set_policy(parent, IsolationPolicy{}));
  IsolationPolicy narrower = required;
  narrower.restrict_memory_bytes(512);
  narrower.restrict_process_count(4);
  narrower.forbid_host_path("/other");
  REQUIRE(isolation.set_policy(parent, narrower));
  REQUIRE_FALSE(isolation.set_policy(child, required));
  REQUIRE(isolation.validate(parent, child, narrower) == PolicyDecision::allowed);
  REQUIRE(isolation.set_policy(child, narrower));
  REQUIRE_FALSE(isolation.set_policy(child, required));
  REQUIRE(isolation.launch(child, required, "/bin/true", {}).status == LaunchStatus::denied);
  REQUIRE(isolation.launch(child, narrower, "/bin/true", {}).status == LaunchStatus::unsupported);
}

TEST_CASE("PRE-05 independent siblings are unaffected by each other's policies", "[isolation][preflight]") {
  Supervisor s;
  LinuxIsolation isolation{s};
  auto first = child_of(s, s.root());
  auto second = child_of(s, s.root());
  IsolationPolicy first_policy;
  first_policy.require(IsolationRequirement::seccomp_filter);
  REQUIRE(isolation.set_policy(first, first_policy));
  REQUIRE(isolation.validate(s.root(), second, {}) == PolicyDecision::allowed);
  REQUIRE(isolation.launch(second, {}, "/bin/true", {}).status == LaunchStatus::unsupported);
}

TEST_CASE("PRE-06 stopped, unrelated, and foreign domains reject policy admission", "[isolation][preflight]") {
  Supervisor s, foreign;
  LinuxIsolation isolation{s};
  auto child = child_of(s, s.root());
  auto other = child_of(s, s.root());
  auto foreign_child = child_of(foreign, foreign.root());
  REQUIRE(isolation.validate(child, other, {}) == PolicyDecision::denied);
  REQUIRE(isolation.validate(foreign_child, child, {}) == PolicyDecision::denied);
  REQUIRE_FALSE(isolation.set_policy(foreign_child, {}));
  REQUIRE(s.stop_domain(child));
  REQUIRE(isolation.validate(s.root(), child, {}) == PolicyDecision::denied);
  REQUIRE_FALSE(isolation.set_policy(child, {}));
  REQUIRE(isolation.launch(child, {}, "/bin/true", {}).status == LaunchStatus::denied);
}

TEST_CASE("PRE-07 fault injection is one-shot with zero launched child", "[isolation][preflight]") {
  Supervisor s;
  LinuxIsolation isolation{s};
  const auto child = child_of(s, s.root());
  isolation.fail_next_setup_after(1);
  auto result = isolation.launch(child, {}, "/bin/true", {});
  REQUIRE(result.status == LaunchStatus::setup_failed);
  REQUIRE_FALSE(result.child_pid.has_value());
  result = isolation.launch(child, {}, "/bin/true", {});
  REQUIRE(result.status == LaunchStatus::unsupported);
  REQUIRE_FALSE(result.child_pid.has_value());
}
#endif

#if WORKERS_LINUX_ISOLATION_AVAILABLE
TEST_CASE("PRE-08 concurrent policy admission never publishes an unprotected child", "[isolation][preflight]") {
  Supervisor s;
  LinuxIsolation isolation{s};
  auto child = child_of(s, s.root());
  IsolationPolicy policy;
  policy.require(IsolationRequirement::seccomp_filter);
  REQUIRE(isolation.set_policy(child, policy));
  std::atomic<int> illicit{0};
  std::vector<std::thread> threads;
  for (int i = 0; i != 20; ++i) {
    threads.emplace_back([&, i] {
      if (i % 2 == 0) {
        // A live protected child freezes its ancestor policy. Rejection of
        // this concurrent update is permitted; acceptance is also safe.
        (void)isolation.set_policy(child, policy);
      } else {
        const auto result = isolation.launch(child, policy, "/bin/true", {});
        if (result.status == LaunchStatus::enforced) {
          if (!result.child_pid || !result.enforced_restrictions.contains(
                  IsolationRequirement::seccomp_filter)) ++illicit;
          if (!isolation.stop(child)) ++illicit;
        } else if (result.child_pid.has_value()) ++illicit;
      }
    });
  }
  for (auto& thread : threads) thread.join();
  REQUIRE(illicit.load() == 0);
  REQUIRE_FALSE(isolation.has_kernel_attestation(child));
  REQUIRE(isolation.set_policy(child, policy));
}
#endif

#if WORKERS_LINUX_ISOLATION_AVAILABLE
// v0.9 Slice 08: registration constrains the domain itself as well as its
// descendants. These preflight tests need no privileged kernel features.
TEST_CASE("HARD08 registered own namespace policy cannot be omitted", "[isolation][hardening]") {
  Supervisor s; LinuxIsolation isolation{s};
  const auto domain = child_of(s, s.root());
  const auto sibling = child_of(s, s.root());
  IsolationPolicy required; required.deny_network_egress();
  REQUIRE(isolation.set_policy(domain, required));
  REQUIRE(isolation.validate(s.root(), domain, required) == PolicyDecision::allowed);
  REQUIRE(isolation.validate(s.root(), sibling, {}) == PolicyDecision::allowed);
  REQUIRE(isolation.validate(s.root(), domain, {}) == PolicyDecision::denied);
}

TEST_CASE("HARD08 registered own syscall rule cannot be replaced", "[isolation][hardening]") {
  Supervisor s; LinuxIsolation isolation{s}; const auto d = child_of(s, s.root());
  IsolationPolicy required; required.deny_syscall(SYS_getppid, EPERM);
  REQUIRE(isolation.set_policy(d, required));
  IsolationPolicy weaker; weaker.require(IsolationRequirement::seccomp_filter);
  REQUIRE(isolation.validate(d, d, weaker) == PolicyDecision::denied);
}

TEST_CASE("HARD08 registered own memory limit cannot be widened", "[isolation][hardening]") {
  Supervisor s; LinuxIsolation isolation{s}; const auto d = child_of(s, s.root());
  IsolationPolicy required; required.restrict_memory_bytes(32ULL * 1024 * 1024);
  REQUIRE(isolation.set_policy(d, required));
  IsolationPolicy narrower = required; narrower.restrict_memory_bytes(16ULL * 1024 * 1024);
  REQUIRE(isolation.validate(s.root(), d, narrower) == PolicyDecision::allowed);
  IsolationPolicy wider = required; wider.restrict_memory_bytes(64ULL * 1024 * 1024);
  REQUIRE(isolation.validate(s.root(), d, wider) == PolicyDecision::denied);
}

TEST_CASE("HARD08 registered own process limit cannot be widened", "[isolation][hardening]") {
  Supervisor s; LinuxIsolation isolation{s}; const auto d = child_of(s, s.root());
  IsolationPolicy required; required.restrict_process_count(2);
  REQUIRE(isolation.set_policy(d, required));
  IsolationPolicy wider = required; wider.restrict_process_count(3);
  REQUIRE(isolation.validate(s.root(), d, wider) == PolicyDecision::denied);
}

TEST_CASE("HARD08 registered root policy constrains root launches too", "[isolation][hardening]") {
  Supervisor s; LinuxIsolation isolation{s};
  IsolationPolicy required; required.require(IsolationRequirement::seccomp_filter);
  REQUIRE(isolation.set_policy(s.root(), required));
  REQUIRE(isolation.validate(s.root(), s.root(), required) == PolicyDecision::allowed);
  REQUIRE(isolation.validate(s.root(), s.root(), {}) == PolicyDecision::denied);
}
#endif
