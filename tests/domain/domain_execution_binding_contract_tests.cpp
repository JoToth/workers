// Workers v0.5.0-preview.9 — execution-context binding, intentionally RED.
// A binding is a *logical record*, NOT evidence that an OS process, thread,
// sandbox, namespace, or security isolation boundary has been provisioned.
// Planned API: <Workers/runtime/execution_bindings.hpp>, provisional only.
// ExecutionBindings(Supervisor&), create_context(DomainHandle, ExecutionKind),
// bind_worker(WorkerHandle, ExecutionHandle), unbind_worker(WorkerHandle),
// context_of(WorkerHandle), context_state(ExecutionHandle),
// bound_workers(ExecutionHandle), stop_context(ExecutionHandle),
// fail_context(ExecutionHandle, ExecutionFailure::boundary_lost).
// ExecutionKind::trusted_in_process / externally_managed_process are
// DECLARED INTENT, not an attested or provisioned backend. Neither kind grants
// capabilities, changes resource ceilings or promises security isolation.

#include <catch2/catch_test_macros.hpp>
#include <Workers/runtime/supervisor.hpp>
#include <atomic>
#include <thread>
#include <vector>

#if __has_include(<Workers/runtime/execution_bindings.hpp>)
#include <Workers/runtime/execution_bindings.hpp>
#define WORKERS_EXECUTION_BINDINGS_AVAILABLE 1
#else
#define WORKERS_EXECUTION_BINDINGS_AVAILABLE 0
#endif

#if WORKERS_EXECUTION_BINDINGS_AVAILABLE
namespace {
using namespace Workers::runtime;
CapabilitySet grant() { return CapabilitySet::of({Capability::create_domain}); }
DomainHandle running_child(Supervisor& s, DomainHandle parent) {
  auto d = s.create_domain(parent, grant());
  REQUIRE(d.has_value());
  REQUIRE(s.start_domain(*d));
  return *d;
}
WorkerHandle running_worker(Supervisor& s, DomainHandle domain) {
  auto w = s.attach_worker(domain);
  REQUIRE(w.has_value());
  REQUIRE(s.start_worker(*w));
  return *w;
}
ExecutionHandle context(ExecutionBindings& b, DomainHandle d,
                        ExecutionKind k = ExecutionKind::trusted_in_process) {
  auto c = b.create_context(d, k);
  REQUIRE(c.has_value());
  return *c;
}
}

TEST_CASE("EX-01 context has explicit kind and owning logical domain", "[execution][binding]") {
  Supervisor s;
  ExecutionBindings b{s};
  auto d = running_child(s, s.root());
  auto c = context(b, d);
  REQUIRE(b.context_state(c) == ExecutionState::active);
  REQUIRE(b.context_owner(c) == d);
  REQUIRE(b.context_kind(c) == ExecutionKind::trusted_in_process);
}

TEST_CASE("EX-01 externally managed process kind does not assert isolation", "[execution][binding]") {
  Supervisor s;
  ExecutionBindings b{s};
  auto d = running_child(s, s.root());
  auto c = context(b, d, ExecutionKind::externally_managed_process);
  REQUIRE(b.context_kind(c) == ExecutionKind::externally_managed_process);
  REQUIRE_FALSE(b.is_os_isolation_verified(c));
  REQUIRE(b.context_state(c) == ExecutionState::active);
}

TEST_CASE("EX-01 two workers can share one execution context", "[execution][binding]") {
  Supervisor s;
  ExecutionBindings b{s};
  auto d = running_child(s, s.root());
  auto a = running_worker(s, d);
  auto w = running_worker(s, d);
  auto c = context(b, d);
  REQUIRE(b.bind_worker(a, c));
  REQUIRE(b.bind_worker(w, c));
  REQUIRE(b.context_of(a) == c);
  REQUIRE(b.context_of(w) == c);
  REQUIRE(b.bound_workers(c).size() == 2);
}

TEST_CASE("EX-01 a worker has at most one context and duplicate bind rejects", "[execution][binding]") {
  Supervisor s;
  ExecutionBindings b{s};
  auto d = running_child(s, s.root());
  auto w = running_worker(s, d);
  auto a = context(b, d);
  auto other = context(b, d);
  REQUIRE(b.bind_worker(w, a));
  REQUIRE_FALSE(b.bind_worker(w, a));
  REQUIRE_FALSE(b.bind_worker(w, other));
  REQUIRE(b.context_of(w) == a);
  REQUIRE(b.bound_workers(other).empty());
}

TEST_CASE("EX-02 contexts in one domain do not implicitly share worker membership", "[execution][binding]") {
  Supervisor s;
  ExecutionBindings b{s};
  auto d = running_child(s, s.root());
  auto a = running_worker(s, d);
  auto w = running_worker(s, d);
  auto c1 = context(b, d);
  auto c2 = context(b, d);
  REQUIRE(b.bind_worker(a, c1));
  REQUIRE(b.bind_worker(w, c2));
  REQUIRE(b.bound_workers(c1) == std::vector<WorkerHandle>{a});
  REQUIRE(b.bound_workers(c2) == std::vector<WorkerHandle>{w});
}

TEST_CASE("EX-02 a worker cannot cross the owning execution domain", "[execution][binding]") {
  Supervisor s;
  ExecutionBindings b{s};
  auto a = running_child(s, s.root());
  auto other = running_child(s, s.root());
  auto w = running_worker(s, a);
  auto c = context(b, other);
  REQUIRE_FALSE(b.bind_worker(w, c));
  REQUIRE_FALSE(b.context_of(w).has_value());
  REQUIRE(b.bound_workers(c).empty());
}

TEST_CASE("EX-02 context provisioning rejects nonrunning and terminal domains", "[execution][binding]") {
  Supervisor s;
  ExecutionBindings b{s};
  auto pending = s.create_domain(s.root(), grant());
  REQUIRE(pending.has_value());
  REQUIRE_FALSE(b.create_context(*pending, ExecutionKind::trusted_in_process).has_value());
  REQUIRE(s.start_domain(*pending));
  auto c = context(b, *pending);
  REQUIRE(s.stop_domain(*pending));
  REQUIRE_FALSE(b.create_context(*pending, ExecutionKind::trusted_in_process).has_value());
  REQUIRE_FALSE(b.bind_worker(running_worker(s, s.root()), c)); // different owner domain
  REQUIRE(b.context_state(c) == ExecutionState::stopped);
}

TEST_CASE("EX-02 worker stop removes its active binding without ending sibling", "[execution][binding]") {
  Supervisor s;
  ExecutionBindings b{s};
  auto d = running_child(s, s.root());
  auto a = running_worker(s, d);
  auto w = running_worker(s, d);
  auto c = context(b, d);
  REQUIRE(b.bind_worker(a, c));
  REQUIRE(b.bind_worker(w, c));
  REQUIRE(s.stop_worker(a));
  REQUIRE_FALSE(b.context_of(a).has_value());
  REQUIRE(b.context_of(w) == c);
  REQUIRE(b.bound_workers(c) == std::vector<WorkerHandle>{w});
}

TEST_CASE("EX-03 isolated worker task failure does not fail shared context", "[execution][binding]") {
  Supervisor s;
  ExecutionBindings b{s};
  auto d = running_child(s, s.root());
  auto a = running_worker(s, d);
  auto w = running_worker(s, d);
  auto c = context(b, d);
  REQUIRE(b.bind_worker(a, c));
  REQUIRE(b.bind_worker(w, c));
  REQUIRE(s.fail_worker(a, FailureReason::task_failed));
  REQUIRE(b.context_state(c) == ExecutionState::active);
  REQUIRE_FALSE(b.context_of(a).has_value());
  REQUIRE(b.context_of(w) == c);
  REQUIRE(s.is_worker_live(w));
}

TEST_CASE("EX-03 reported shared context loss fails every bound worker only", "[execution][binding]") {
  Supervisor s;
  ExecutionBindings b{s};
  auto d = running_child(s, s.root());
  auto a = running_worker(s, d);
  auto w = running_worker(s, d);
  auto survivor = running_worker(s, d);
  auto failed = context(b, d);
  auto other = context(b, d);
  REQUIRE(b.bind_worker(a, failed));
  REQUIRE(b.bind_worker(w, failed));
  REQUIRE(b.bind_worker(survivor, other));
  REQUIRE(b.fail_context(failed, ExecutionFailure::boundary_lost));
  REQUIRE(b.context_state(failed) == ExecutionState::failed);
  REQUIRE(s.worker_state(a) == WorkerLifecycleState::failed);
  REQUIRE(s.worker_state(w) == WorkerLifecycleState::failed);
  REQUIRE(s.is_worker_live(survivor));
  REQUIRE(b.context_state(other) == ExecutionState::active);
  REQUIRE(s.is_domain_live(d));
  REQUIRE_FALSE(b.bind_worker(survivor, failed));
}

TEST_CASE("EX-03 stopping context is terminal and cannot resurrect stale binding", "[execution][binding]") {
  Supervisor s;
  ExecutionBindings b{s};
  auto d = running_child(s, s.root());
  auto w = running_worker(s, d);
  auto c = context(b, d);
  REQUIRE(b.bind_worker(w, c));
  REQUIRE(b.stop_context(c));
  REQUIRE_FALSE(b.stop_context(c));
  REQUIRE_FALSE(b.fail_context(c, ExecutionFailure::boundary_lost));
  REQUIRE(b.context_state(c) == ExecutionState::stopped);
  REQUIRE(s.worker_state(w) == WorkerLifecycleState::stopped);
  REQUIRE_FALSE(b.bind_worker(w, c));
}

TEST_CASE("EX-03 foreign handles and parent shutdown cannot revive contexts", "[execution][binding]") {
  Supervisor s1;
  Supervisor s2;
  ExecutionBindings a{s1};
  ExecutionBindings b{s2};
  auto d = running_child(s1, s1.root());
  auto w = running_worker(s1, d);
  auto c = context(a, d);
  REQUIRE(a.bind_worker(w, c));
  REQUIRE_FALSE(b.context_state(c).has_value());
  REQUIRE_FALSE(b.context_of(w).has_value());
  REQUIRE_FALSE(b.bind_worker(w, c));
  REQUIRE_FALSE(b.stop_context(c));
  REQUIRE(s1.stop_domain(d));
  REQUIRE(a.context_state(c) == ExecutionState::stopped);
  REQUIRE_FALSE(a.context_of(w).has_value());
  REQUIRE_FALSE(a.fail_context(c, ExecutionFailure::boundary_lost));
}

TEST_CASE("EX-02 concurrent binding of one worker never creates double ownership", "[execution][binding]") {
  Supervisor s;
  ExecutionBindings b{s};
  auto d = running_child(s, s.root());
  auto w = running_worker(s, d);
  auto a = context(b, d);
  auto other = context(b, d);
  std::atomic<bool> go{false};
  std::atomic<int> admitted{0};
  std::thread t1([&] {
    while (!go.load(std::memory_order_acquire)) std::this_thread::yield();
    if (b.bind_worker(w, a)) ++admitted;
  });
  std::thread t2([&] {
    while (!go.load(std::memory_order_acquire)) std::this_thread::yield();
    if (b.bind_worker(w, other)) ++admitted;
  });
  go.store(true, std::memory_order_release);
  t1.join();
  t2.join();
  REQUIRE(admitted == 1);
  auto actual = b.context_of(w);
  REQUIRE(actual.has_value());
  REQUIRE((*actual == a || *actual == other));
  REQUIRE(b.bound_workers(a).size() + b.bound_workers(other).size() == 1);
}

TEST_CASE("EX-02 unbind is explicit and does not stop a running worker", "[execution][binding]") {
  Supervisor s;
  ExecutionBindings b{s};
  auto d = running_child(s, s.root());
  auto w = running_worker(s, d);
  auto c = context(b, d);
  REQUIRE_FALSE(b.unbind_worker(w));
  REQUIRE(b.bind_worker(w, c));
  REQUIRE(b.unbind_worker(w));
  REQUIRE_FALSE(b.unbind_worker(w));
  REQUIRE_FALSE(b.context_of(w).has_value());
  REQUIRE(s.is_worker_live(w));
  REQUIRE(b.context_state(c) == ExecutionState::active);
  REQUIRE(b.bind_worker(w, c));
}

TEST_CASE("EX-02 unknown and foreign context queries fail closed", "[execution][binding]") {
  Supervisor s;
  ExecutionBindings a{s};
  ExecutionBindings b{s};
  auto d = running_child(s, s.root());
  auto c = context(a, d);
  REQUIRE_FALSE(b.context_owner(c).has_value());
  REQUIRE_FALSE(b.context_kind(c).has_value());
  REQUIRE_FALSE(b.context_state(c).has_value());
  REQUIRE(b.bound_workers(c).empty());
  REQUIRE(a.context_owner(c) == d);
  REQUIRE_FALSE(a.is_os_isolation_verified(c));
}

#else
// Deliberate missing-feature RED. After implementing the header the real
// behavioral assertions above execute; no test is made to pass by a stub.
#define EXEC_BINDING_RED(name, why) \
  TEST_CASE(name, "[execution][binding][red]") { FAIL(why); }
EXEC_BINDING_RED("EX-01 context has explicit kind and owning logical domain", "RED EX-01: execution context identity and ownership are missing")
EXEC_BINDING_RED("EX-01 externally managed process kind does not assert isolation", "RED EX-01: execution backend intent cannot be represented independently of OS assurance")
EXEC_BINDING_RED("EX-01 two workers can share one execution context", "RED EX-01: shared context membership is missing")
EXEC_BINDING_RED("EX-01 a worker has at most one context and duplicate bind rejects", "RED EX-01: exclusive worker binding is missing")
EXEC_BINDING_RED("EX-02 contexts in one domain do not implicitly share worker membership", "RED EX-02: independent context membership is missing")
EXEC_BINDING_RED("EX-02 a worker cannot cross the owning execution domain", "RED EX-02: cross-domain context admission is not checked")
EXEC_BINDING_RED("EX-02 context provisioning rejects nonrunning and terminal domains", "RED EX-02: lifecycle-aware context admission is missing")
EXEC_BINDING_RED("EX-02 worker stop removes its active binding without ending sibling", "RED EX-02: worker lifecycle does not invalidate binding")
EXEC_BINDING_RED("EX-03 isolated worker task failure does not fail shared context", "RED EX-03: worker failure and context failure are not distinguished")
EXEC_BINDING_RED("EX-03 reported shared context loss fails every bound worker only", "RED EX-03: context-scoped failure propagation is missing")
EXEC_BINDING_RED("EX-03 stopping context is terminal and cannot resurrect stale binding", "RED EX-03: context teardown and stale bind protection are absent")
EXEC_BINDING_RED("EX-03 foreign handles and parent shutdown cannot revive contexts", "RED EX-03: supervisor-scoped handles and teardown integration are absent")
EXEC_BINDING_RED("EX-02 concurrent binding of one worker never creates double ownership", "RED EX-02: atomic worker-to-context admission is absent")
#undef EXEC_BINDING_RED
#endif
