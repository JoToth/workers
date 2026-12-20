// Workers v0.5.0-preview.7 — Supervisor lifecycle contract, intentional RED.
// Logical domain/worker supervision only: no Linux sandbox, process pool,
// automatic restart, or physical execution-boundary enforcement is asserted.
//
// Provisional GREEN API (not frozen): <Workers/runtime/supervisor.hpp>
//   Supervisor [constructor accepting optional ResourceLimits]
//   root() -> DomainHandle
//   create_domain(DomainHandle, CapabilitySet) -> optional<DomainHandle>
//   attach_worker(DomainHandle) -> optional<WorkerHandle>
//   start_domain(DomainHandle), start_worker(WorkerHandle) -> bool
//   stop_worker(WorkerHandle), stop_domain(DomainHandle) -> bool
//   fail_worker(WorkerHandle, FailureReason), fail_domain(DomainHandle, FailureReason) -> bool
//   domain_state(DomainHandle) -> optional<DomainLifecycleState>
//   worker_state(WorkerHandle) -> optional<WorkerLifecycleState>
//   is_domain_live(DomainHandle), is_worker_live(WorkerHandle) -> bool
//   lifecycle_events() -> vector<LifecycleEvent> {kind,domain,worker}
//   resource_usage(DomainHandle) -> optional<ResourceAmounts>
//
// Existing DomainTree identity, capability and resource behavior must be
// preserved. Tombstone state inspection is permitted; stopped handles cannot
// perform operations. Terminal outcomes are unique per generation.

#include <catch2/catch_test_macros.hpp>
#include <Workers/runtime/domain_tree.hpp>
#include <Workers/runtime/domain_capabilities.hpp>
#include <Workers/runtime/domain_resources.hpp>

#include <atomic>
#include <cstddef>
#include <mutex>
#include <thread>
#include <vector>

#if __has_include(<Workers/runtime/supervisor.hpp>)
#include <Workers/runtime/supervisor.hpp>
#define WORKERS_SUPERVISOR_CONTRACT_AVAILABLE 1
#else
#define WORKERS_SUPERVISOR_CONTRACT_AVAILABLE 0
#endif

#if WORKERS_SUPERVISOR_CONTRACT_AVAILABLE
namespace {
using namespace Workers::runtime;

CapabilitySet delegated() { return CapabilitySet::of({Capability::create_domain}); }

DomainHandle child_of(Supervisor& s, DomainHandle p) {
  const auto child = s.create_domain(p, delegated());
  REQUIRE(child.has_value());
  return *child;
}

WorkerHandle worker_of(Supervisor& s, DomainHandle domain) {
  const auto worker = s.attach_worker(domain);
  REQUIRE(worker.has_value());
  return *worker;
}
}

TEST_CASE("LC-01 supervisor owns one running host root", "[supervisor][lifecycle]") {
  Supervisor s;
  const auto root = s.root();
  REQUIRE(s.is_domain_live(root));
  REQUIRE(s.domain_state(root) == DomainLifecycleState::running);
  REQUIRE_FALSE(s.stop_domain(root)); // root is managed by the supervisor lifetime
}

TEST_CASE("LC-01 child domain transitions created to running", "[supervisor][lifecycle]") {
  Supervisor s;
  const auto child = child_of(s, s.root());
  REQUIRE(s.domain_state(child) == DomainLifecycleState::created);
  REQUIRE(s.start_domain(child));
  REQUIRE(s.domain_state(child) == DomainLifecycleState::running);
  REQUIRE_FALSE(s.start_domain(child));
}

TEST_CASE("LC-01 shared domain permits independent worker lifecycle", "[supervisor][lifecycle]") {
  Supervisor s;
  const auto domain = child_of(s, s.root());
  REQUIRE(s.start_domain(domain));
  const auto a = worker_of(s, domain);
  const auto b = worker_of(s, domain);
  REQUIRE(s.start_worker(a));
  REQUIRE(s.start_worker(b));
  REQUIRE(s.stop_worker(a));
  REQUIRE_FALSE(s.is_worker_live(a));
  REQUIRE(s.is_worker_live(b));
  REQUIRE(s.worker_state(b) == WorkerLifecycleState::running);
  REQUIRE(s.is_domain_live(domain));
}

TEST_CASE("LC-02 stopping a parent stops descendants and own workers", "[supervisor][lifecycle]") {
  Supervisor s;
  const auto parent = child_of(s, s.root());
  const auto nested = child_of(s, parent);
  const auto grandchild = child_of(s, nested);
  REQUIRE(s.start_domain(parent));
  REQUIRE(s.start_domain(nested));
  REQUIRE(s.start_domain(grandchild));
  const auto a = worker_of(s, parent);
  const auto b = worker_of(s, grandchild);
  REQUIRE(s.start_worker(a));
  REQUIRE(s.start_worker(b));
  REQUIRE(s.stop_domain(parent));
  REQUIRE_FALSE(s.is_domain_live(parent));
  REQUIRE_FALSE(s.is_domain_live(nested));
  REQUIRE_FALSE(s.is_domain_live(grandchild));
  REQUIRE_FALSE(s.is_worker_live(a));
  REQUIRE_FALSE(s.is_worker_live(b));
}

TEST_CASE("LC-02 descendant teardown precedes parent terminal event", "[supervisor][lifecycle]") {
  Supervisor s;
  const auto parent = child_of(s, s.root());
  const auto nested = child_of(s, parent);
  REQUIRE(s.start_domain(parent));
  REQUIRE(s.start_domain(nested));
  REQUIRE(s.stop_domain(parent));
  const auto events = s.lifecycle_events();
  std::size_t nested_at = events.size();
  std::size_t parent_at = events.size();
  for (std::size_t i = 0; i < events.size(); ++i) {
    if (events[i].kind != LifecycleEventKind::domain_stopped) continue;
    if (events[i].domain == nested) nested_at = i;
    if (events[i].domain == parent) parent_at = i;
  }
  REQUIRE(nested_at < parent_at);
  REQUIRE(parent_at < events.size());
}

TEST_CASE("LC-02 sibling survives parent-subtree shutdown", "[supervisor][lifecycle]") {
  Supervisor s;
  const auto a = child_of(s, s.root());
  const auto b = child_of(s, s.root());
  REQUIRE(s.start_domain(a));
  REQUIRE(s.start_domain(b));
  const auto w = worker_of(s, b);
  REQUIRE(s.start_worker(w));
  REQUIRE(s.stop_domain(a));
  REQUIRE(s.is_domain_live(b));
  REQUIRE(s.is_worker_live(w));
  REQUIRE(s.worker_state(w) == WorkerLifecycleState::running);
}

TEST_CASE("LC-02 stopped domain rejects admission and second stop", "[supervisor][lifecycle]") {
  Supervisor s;
  const auto a = child_of(s, s.root());
  REQUIRE(s.stop_domain(a));
  REQUIRE_FALSE(s.stop_domain(a));
  REQUIRE_FALSE(s.start_domain(a));
  REQUIRE_FALSE(s.attach_worker(a).has_value());
  REQUIRE_FALSE(s.create_domain(a, delegated()).has_value());
}

TEST_CASE("LC-01 failure of one logical worker preserves sibling", "[supervisor][lifecycle]") {
  Supervisor s;
  const auto domain = child_of(s, s.root());
  REQUIRE(s.start_domain(domain));
  const auto a = worker_of(s, domain);
  const auto b = worker_of(s, domain);
  REQUIRE(s.start_worker(a));
  REQUIRE(s.start_worker(b));
  REQUIRE(s.fail_worker(a, FailureReason::task_failed));
  REQUIRE(s.worker_state(a) == WorkerLifecycleState::failed);
  REQUIRE_FALSE(s.is_worker_live(a));
  REQUIRE(s.worker_state(b) == WorkerLifecycleState::running);
  REQUIRE(s.is_domain_live(domain));
}

TEST_CASE("LC-03 shared execution-boundary loss invalidates subtree", "[supervisor][lifecycle]") {
  Supervisor s;
  const auto domain = child_of(s, s.root());
  const auto nested = child_of(s, domain);
  REQUIRE(s.start_domain(domain));
  REQUIRE(s.start_domain(nested));
  const auto a = worker_of(s, domain);
  const auto b = worker_of(s, nested);
  REQUIRE(s.start_worker(a));
  REQUIRE(s.start_worker(b));
  REQUIRE(s.fail_domain(domain, FailureReason::execution_boundary_lost));
  REQUIRE(s.domain_state(domain) == DomainLifecycleState::failed);
  REQUIRE_FALSE(s.is_worker_live(a));
  REQUIRE_FALSE(s.is_worker_live(b));
  REQUIRE_FALSE(s.is_domain_live(nested));
}

TEST_CASE("LC-03 failure generation cannot be restarted or reused", "[supervisor][lifecycle]") {
  Supervisor s;
  const auto domain = child_of(s, s.root());
  REQUIRE(s.start_domain(domain));
  REQUIRE(s.fail_domain(domain, FailureReason::execution_boundary_lost));
  REQUIRE_FALSE(s.start_domain(domain));
  REQUIRE_FALSE(s.fail_domain(domain, FailureReason::execution_boundary_lost));
  const auto replacement = child_of(s, s.root());
  REQUIRE(replacement != domain);
  REQUIRE_FALSE(s.attach_worker(domain).has_value());
  REQUIRE(s.start_domain(replacement));
}

TEST_CASE("LC-02 foreign supervisor handles cannot mutate lifecycle", "[supervisor][lifecycle]") {
  Supervisor first;
  Supervisor second;
  const auto foreign = child_of(first, first.root());
  REQUIRE_FALSE(second.start_domain(foreign));
  REQUIRE_FALSE(second.stop_domain(foreign));
  REQUIRE_FALSE(second.fail_domain(foreign, FailureReason::execution_boundary_lost));
  REQUIRE_FALSE(second.domain_state(foreign).has_value());
  REQUIRE(first.is_domain_live(foreign));
}

TEST_CASE("LC-02 concurrent stop and admission leave no live descendants", "[supervisor][lifecycle]") {
  Supervisor s;
  const auto parent = child_of(s, s.root());
  REQUIRE(s.start_domain(parent));
  std::atomic<bool> go{false};
  std::mutex observed_mutex;
  std::vector<DomainHandle> admitted;
  std::thread creator([&] {
    while (!go.load(std::memory_order_acquire)) std::this_thread::yield();
    for (int i = 0; i < 96; ++i) {
      const auto d = s.create_domain(parent, delegated());
      if (d) {
        (void)s.start_domain(*d);
        std::lock_guard lock(observed_mutex);
        admitted.push_back(*d);
      }
    }
  });
  go.store(true, std::memory_order_release);
  const bool stopped = s.stop_domain(parent);
  creator.join();
  REQUIRE(stopped);
  for (auto domain : admitted) REQUIRE_FALSE(s.is_domain_live(domain));
  REQUIRE_FALSE(s.is_domain_live(parent));
  REQUIRE_FALSE(s.create_domain(parent, delegated()).has_value());
  REQUIRE_FALSE(s.attach_worker(parent).has_value());
}

#else
// The absence of this header is the intended pre-GREEN RED, not a compile
// failure. Once the header exists all tests above execute real assertions.
#define SUPERVISOR_RED(name, reason) \
  TEST_CASE(name, "[supervisor][lifecycle][red]") { FAIL(reason); }
SUPERVISOR_RED("LC-01 supervisor owns one running host root", "RED LC-01: Supervisor root lifecycle API is missing")
SUPERVISOR_RED("LC-01 child domain transitions created to running", "RED LC-01: domain start/state API is missing")
SUPERVISOR_RED("LC-01 shared domain permits independent worker lifecycle", "RED LC-01: worker lifecycle within shared domain is missing")
SUPERVISOR_RED("LC-02 stopping a parent stops descendants and own workers", "RED LC-02: hierarchical domain teardown is missing")
SUPERVISOR_RED("LC-02 descendant teardown precedes parent terminal event", "RED LC-02: leaf-to-root lifecycle event ordering is missing")
SUPERVISOR_RED("LC-02 sibling survives parent-subtree shutdown", "RED LC-02: sibling isolation of lifecycle teardown is missing")
SUPERVISOR_RED("LC-02 stopped domain rejects admission and second stop", "RED LC-02: terminal admission and idempotent stop semantics are missing")
SUPERVISOR_RED("LC-01 failure of one logical worker preserves sibling", "RED LC-01: independent logical worker failure handling is missing")
SUPERVISOR_RED("LC-03 shared execution-boundary loss invalidates subtree", "RED LC-03: shared-boundary failure propagation is missing")
SUPERVISOR_RED("LC-03 failure generation cannot be restarted or reused", "RED LC-03: failed generation invalidation is missing")
SUPERVISOR_RED("LC-02 foreign supervisor handles cannot mutate lifecycle", "RED LC-02: supervisor identity scoping is missing")
SUPERVISOR_RED("LC-02 concurrent stop and admission leave no live descendants", "RED LC-02: synchronized terminal admission is missing")
#undef SUPERVISOR_RED
#endif

#if WORKERS_SUPERVISOR_CONTRACT_AVAILABLE
TEST_CASE("LC-02 foreign worker and unknown domain queries are rejected", "[supervisor][lifecycle]") {
  Supervisor first;
  Supervisor second;
  const auto domain = child_of(first, first.root());
  REQUIRE(first.start_domain(domain));
  const auto worker = worker_of(first, domain);
  // Cover Supervisor::worker_domain() on both accepted and foreign worker handles.
  // A foreign Supervisor must not disclose or infer the owning domain.
  REQUIRE(first.worker_domain(worker) == domain);
  REQUIRE_FALSE(second.worker_domain(worker).has_value());
  REQUIRE_FALSE(second.worker_state(worker).has_value());
  REQUIRE_FALSE(second.domain_state(domain).has_value());
  REQUIRE_FALSE(second.resource_usage(domain).has_value());
  REQUIRE_FALSE(second.stop_worker(worker));
  REQUIRE_FALSE(second.start_worker(worker));
  REQUIRE_FALSE(second.fail_worker(worker, FailureReason::task_failed));
  REQUIRE_FALSE(second.is_worker_live(worker));
}

TEST_CASE("LC-03 resource query follows live domain and failure reason is validated", "[supervisor][lifecycle]") {
  Supervisor s;
  const auto child = child_of(s, s.root());
  REQUIRE(s.resource_usage(child).has_value());
  REQUIRE_FALSE(s.fail_domain(child, FailureReason::task_failed));
  REQUIRE(s.start_domain(child));
  REQUIRE(s.resource_usage(child).has_value());
  REQUIRE(s.stop_domain(child));
  REQUIRE_FALSE(s.resource_usage(child).has_value());
}
#endif
