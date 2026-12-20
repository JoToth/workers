// v0.5.0-preview.13: intentional backend-lifecycle contract RED.
// Events are supplied by an adapter for a real backend. Creating a logical
// execution context must NOT itself be interpreted as an OS/thread launch.
// The two backend kinds below describe event provenance, not isolation proof.
#include <catch2/catch_test_macros.hpp>
#include <Workers/runtime/execution_bindings.hpp>
#include <Workers/runtime/supervisor.hpp>

#include <atomic>
#include <thread>
#include <vector>

#if __has_include(<Workers/runtime/backend_lifecycle.hpp>)
#include <Workers/runtime/backend_lifecycle.hpp>
#define WORKERS_BACKEND_LIFECYCLE_AVAILABLE 1
#else
#define WORKERS_BACKEND_LIFECYCLE_AVAILABLE 0
#endif

#if WORKERS_BACKEND_LIFECYCLE_AVAILABLE
namespace {
using namespace Workers::runtime;
CapabilitySet grant() { return CapabilitySet::of({Capability::create_domain}); }
DomainHandle child(Supervisor& s) {
  auto d = s.create_domain(s.root(), grant());
  REQUIRE(d.has_value());
  REQUIRE(s.start_domain(*d));
  return *d;
}
WorkerHandle worker(Supervisor& s, DomainHandle d) {
  auto w = s.attach_worker(d);
  REQUIRE(w.has_value());
  REQUIRE(s.start_worker(*w));
  return *w;
}
ExecutionHandle context(ExecutionBindings& b, DomainHandle d, ExecutionKind k) {
  auto c = b.create_context(d, k);
  REQUIRE(c.has_value());
  return *c;
}
}

TEST_CASE("BE-01 in-process backend start is a separately observed transition", "[backend][contract]") {
  Supervisor s; ExecutionBindings b{s}; BackendLifecycleBridge bridge{s, b};
  auto d = child(s); auto c = context(b, d, ExecutionKind::trusted_in_process);
  REQUIRE(bridge.attach_context(c, BackendKind::in_process_thread));
  REQUIRE(bridge.backend_state(c) == BackendState::registered);
  REQUIRE(bridge.report_started(c));
  REQUIRE(bridge.backend_state(c) == BackendState::running);
  REQUIRE(b.context_state(c) == ExecutionState::active);
}

TEST_CASE("BE-01 process backend start is not an isolation attestation", "[backend][contract]") {
  Supervisor s; ExecutionBindings b{s}; BackendLifecycleBridge bridge{s, b};
  auto d = child(s); auto c = context(b, d, ExecutionKind::externally_managed_process);
  REQUIRE(bridge.attach_context(c, BackendKind::linux_process_worker));
  REQUIRE(bridge.report_started(c));
  REQUIRE(bridge.backend_state(c) == BackendState::running);
  REQUIRE_FALSE(b.is_os_isolation_verified(c));
}

TEST_CASE("BE-01 backend kind must match logical execution intent", "[backend][contract]") {
  Supervisor s; ExecutionBindings b{s}; BackendLifecycleBridge bridge{s, b};
  auto d = child(s);
  auto a = context(b, d, ExecutionKind::trusted_in_process);
  auto p = context(b, d, ExecutionKind::externally_managed_process);
  REQUIRE_FALSE(bridge.attach_context(a, BackendKind::linux_process_worker));
  REQUIRE_FALSE(bridge.attach_context(p, BackendKind::in_process_thread));
  REQUIRE_FALSE(bridge.backend_state(a).has_value());
  REQUIRE_FALSE(bridge.backend_state(p).has_value());
}

TEST_CASE("BE-02 startup error fails context and releases bound worker", "[backend][contract]") {
  Supervisor s; ExecutionBindings b{s}; BackendLifecycleBridge bridge{s, b};
  auto d = child(s); auto w = worker(s, d);
  auto c = context(b, d, ExecutionKind::externally_managed_process);
  REQUIRE(b.bind_worker(w, c));
  REQUIRE(bridge.attach_context(c, BackendKind::linux_process_worker));
  REQUIRE(bridge.report_start_failed(c));
  REQUIRE(bridge.backend_state(c) == BackendState::failed);
  REQUIRE(b.context_state(c) == ExecutionState::failed);
  REQUIRE(s.worker_state(w) == WorkerLifecycleState::failed);
  REQUIRE_FALSE(b.context_of(w).has_value());
}

TEST_CASE("BE-02 task exit only fails one worker in shared in-process context", "[backend][contract]") {
  Supervisor s; ExecutionBindings b{s}; BackendLifecycleBridge bridge{s, b};
  auto d = child(s); auto w1 = worker(s, d); auto w2 = worker(s, d);
  auto c = context(b, d, ExecutionKind::trusted_in_process);
  REQUIRE(b.bind_worker(w1, c)); REQUIRE(b.bind_worker(w2, c));
  REQUIRE(bridge.attach_context(c, BackendKind::in_process_thread));
  REQUIRE(bridge.report_started(c));
  REQUIRE(bridge.report_worker_failed(w1));
  REQUIRE(s.worker_state(w1) == WorkerLifecycleState::failed);
  REQUIRE(s.worker_state(w2) == WorkerLifecycleState::running);
  REQUIRE(bridge.backend_state(c) == BackendState::running);
  REQUIRE(b.context_of(w2) == c);
}

TEST_CASE("BE-02 unexpected process exit propagates to shared context only", "[backend][contract]") {
  Supervisor s; ExecutionBindings b{s}; BackendLifecycleBridge bridge{s, b};
  auto d = child(s); auto w1 = worker(s, d); auto w2 = worker(s, d); auto survivor = worker(s, d);
  auto c = context(b, d, ExecutionKind::externally_managed_process);
  auto other = context(b, d, ExecutionKind::trusted_in_process);
  REQUIRE(b.bind_worker(w1, c)); REQUIRE(b.bind_worker(w2, c)); REQUIRE(b.bind_worker(survivor, other));
  REQUIRE(bridge.attach_context(c, BackendKind::linux_process_worker));
  REQUIRE(bridge.report_started(c));
  REQUIRE(bridge.report_boundary_lost(c));
  REQUIRE(bridge.backend_state(c) == BackendState::failed);
  REQUIRE(s.worker_state(w1) == WorkerLifecycleState::failed);
  REQUIRE(s.worker_state(w2) == WorkerLifecycleState::failed);
  REQUIRE(s.is_worker_live(survivor));
  REQUIRE(b.context_of(survivor) == other);
}

TEST_CASE("BE-03 graceful backend stop stops shared workers and releases claims", "[backend][contract]") {
  Supervisor s; ExecutionBindings a{s}; ExecutionBindings b{s}; BackendLifecycleBridge bridge{s, a};
  auto d = child(s); auto w = worker(s, d);
  auto c = context(a, d, ExecutionKind::trusted_in_process);
  auto alternative = context(b, d, ExecutionKind::trusted_in_process);
  REQUIRE(a.bind_worker(w, c));
  REQUIRE(bridge.attach_context(c, BackendKind::in_process_thread));
  REQUIRE(bridge.report_started(c));
  REQUIRE(bridge.report_stopped(c));
  REQUIRE(bridge.backend_state(c) == BackendState::stopped);
  REQUIRE(b.context_state(alternative) == ExecutionState::active);
  REQUIRE(s.worker_state(w) == WorkerLifecycleState::stopped);
  REQUIRE_FALSE(a.context_of(w).has_value());
}

TEST_CASE("BE-03 duplicate and contradictory terminal observations reject", "[backend][contract]") {
  Supervisor s; ExecutionBindings b{s}; BackendLifecycleBridge bridge{s, b};
  auto d = child(s); auto c = context(b, d, ExecutionKind::trusted_in_process);
  REQUIRE(bridge.attach_context(c, BackendKind::in_process_thread));
  REQUIRE(bridge.report_started(c));
  REQUIRE_FALSE(bridge.report_started(c));
  REQUIRE(bridge.report_stopped(c));
  REQUIRE_FALSE(bridge.report_stopped(c));
  REQUIRE_FALSE(bridge.report_started(c));
  REQUIRE_FALSE(bridge.report_boundary_lost(c));
  REQUIRE(bridge.backend_state(c) == BackendState::stopped);
}

TEST_CASE("BE-03 startup failure cannot be overwritten by late ready", "[backend][contract]") {
  Supervisor s; ExecutionBindings b{s}; BackendLifecycleBridge bridge{s, b};
  auto d = child(s); auto c = context(b, d, ExecutionKind::externally_managed_process);
  REQUIRE(bridge.attach_context(c, BackendKind::linux_process_worker));
  REQUIRE(bridge.report_start_failed(c));
  REQUIRE_FALSE(bridge.report_started(c));
  REQUIRE_FALSE(bridge.report_stopped(c));
  REQUIRE(bridge.backend_state(c) == BackendState::failed);
}

TEST_CASE("BE-03 foreign contexts and foreign workers cannot inject events", "[backend][contract]") {
  Supervisor s1, s2; ExecutionBindings b1{s1}, b2{s2};
  BackendLifecycleBridge bridge{s1, b1};
  auto d1 = child(s1), d2 = child(s2);
  auto c1 = context(b1, d1, ExecutionKind::trusted_in_process);
  auto c2 = context(b2, d2, ExecutionKind::trusted_in_process);
  auto w2 = worker(s2, d2);
  REQUIRE_FALSE(bridge.attach_context(c2, BackendKind::in_process_thread));
  REQUIRE_FALSE(bridge.report_started(c2));
  REQUIRE_FALSE(bridge.report_worker_failed(w2));
  REQUIRE(bridge.attach_context(c1, BackendKind::in_process_thread));
  REQUIRE(bridge.backend_state(c1) == BackendState::registered);
}

TEST_CASE("BE-03 parent shutdown rejects backend resurrection", "[backend][contract]") {
  Supervisor s; ExecutionBindings b{s}; BackendLifecycleBridge bridge{s, b};
  auto d = child(s); auto w = worker(s, d);
  auto c = context(b, d, ExecutionKind::trusted_in_process);
  REQUIRE(b.bind_worker(w, c));
  REQUIRE(bridge.attach_context(c, BackendKind::in_process_thread));
  REQUIRE(bridge.report_started(c));
  REQUIRE(s.stop_domain(d));
  REQUIRE_FALSE(bridge.report_started(c));
  REQUIRE_FALSE(bridge.report_worker_failed(w));
  REQUIRE_FALSE(bridge.report_boundary_lost(c));
  REQUIRE_FALSE(b.context_of(w).has_value());
  REQUIRE_FALSE(s.is_domain_live(d));
}

TEST_CASE("BE-03 concurrent started and startup failure have one terminal-consistent outcome", "[backend][contract]") {
  Supervisor s; ExecutionBindings b{s}; BackendLifecycleBridge bridge{s, b};
  auto d = child(s); auto c = context(b, d, ExecutionKind::externally_managed_process);
  REQUIRE(bridge.attach_context(c, BackendKind::linux_process_worker));
  std::atomic<bool> go{false}; std::atomic<int> wins{0};
  std::thread t1([&] {
    while (!go.load(std::memory_order_acquire)) std::this_thread::yield();
    if (bridge.report_started(c)) ++wins;
  });
  std::thread t2([&] {
    while (!go.load(std::memory_order_acquire)) std::this_thread::yield();
    if (bridge.report_start_failed(c)) ++wins;
  });
  go.store(true, std::memory_order_release);
  t1.join(); t2.join();
  auto state = bridge.backend_state(c);
  REQUIRE(state.has_value());
  REQUIRE((*state == BackendState::running || *state == BackendState::failed));
  // If ready won first, the later startup-failure observation is invalid.
  REQUIRE(wins.load() == 1);
}
#else
// One intentionally RED case per future behavioral contract; no production
// implementation or fake GREEN behavior is introduced by this test suite.
#define BACKEND_RED_CASE(name, message) TEST_CASE(name, "[backend][red]") { FAIL(message); }
BACKEND_RED_CASE("BE-01 in-process backend start is a separately observed transition", "RED BE-01: backend lifecycle adapter and explicit ready observation are absent")
BACKEND_RED_CASE("BE-01 process backend start is not an isolation attestation", "RED BE-01: process backend readiness is not integrated")
BACKEND_RED_CASE("BE-01 backend kind must match logical execution intent", "RED BE-01: backend kind and context intent cannot be checked")
BACKEND_RED_CASE("BE-02 startup error fails context and releases bound worker", "RED BE-02: start failure has no lifecycle bridge")
BACKEND_RED_CASE("BE-02 task exit only fails one worker in shared in-process context", "RED BE-02: worker-local backend failure handling is absent")
BACKEND_RED_CASE("BE-02 unexpected process exit propagates to shared context only", "RED BE-02: shared backend exit propagation is absent")
BACKEND_RED_CASE("BE-03 graceful backend stop stops shared workers and releases claims", "RED BE-03: backend teardown is not linked to binding reclamation")
BACKEND_RED_CASE("BE-03 duplicate and contradictory terminal observations reject", "RED BE-03: monotonic backend lifecycle is absent")
BACKEND_RED_CASE("BE-03 startup failure cannot be overwritten by late ready", "RED BE-03: late startup observation can resurrect a failed backend")
BACKEND_RED_CASE("BE-03 foreign contexts and foreign workers cannot inject events", "RED BE-03: backend-event identity validation is absent")
BACKEND_RED_CASE("BE-03 parent shutdown rejects backend resurrection", "RED BE-03: backend lifecycle is not coordinated with subtree stop")
BACKEND_RED_CASE("BE-03 concurrent started and startup failure have one terminal-consistent outcome", "RED BE-03: competing backend events lack atomic admission")
#undef BACKEND_RED_CASE
#endif

#if WORKERS_BACKEND_LIFECYCLE_AVAILABLE
TEST_CASE("BE-03 duplicate attachment and pre-ready terminal observations reject", "[backend][regression]") {
  Supervisor s; ExecutionBindings b{s}; BackendLifecycleBridge bridge{s, b};
  auto d = child(s);
  auto c = context(b, d, ExecutionKind::trusted_in_process);
  REQUIRE(bridge.attach_context(c, BackendKind::in_process_thread));
  REQUIRE_FALSE(bridge.attach_context(c, BackendKind::in_process_thread));
  REQUIRE_FALSE(bridge.report_stopped(c));
  REQUIRE_FALSE(bridge.report_boundary_lost(c));
  REQUIRE(bridge.backend_state(c) == BackendState::registered);
}

TEST_CASE("BE-03 running backend rejects belated start failure", "[backend][regression]") {
  Supervisor s; ExecutionBindings b{s}; BackendLifecycleBridge bridge{s, b};
  auto d = child(s);
  auto c = context(b, d, ExecutionKind::externally_managed_process);
  REQUIRE(bridge.attach_context(c, BackendKind::linux_process_worker));
  REQUIRE(bridge.report_started(c));
  REQUIRE_FALSE(bridge.report_start_failed(c));
  REQUIRE(bridge.backend_state(c) == BackendState::running);
}

TEST_CASE("BE-02 unbound and already failed worker events cannot be injected", "[backend][regression]") {
  Supervisor s; ExecutionBindings b{s}; BackendLifecycleBridge bridge{s, b};
  auto d = child(s); auto w = worker(s, d);
  auto c = context(b, d, ExecutionKind::trusted_in_process);
  REQUIRE(bridge.attach_context(c, BackendKind::in_process_thread));
  REQUIRE(bridge.report_started(c));
  REQUIRE_FALSE(bridge.report_worker_failed(w));
  REQUIRE(b.bind_worker(w, c));
  REQUIRE(bridge.report_worker_failed(w));
  REQUIRE_FALSE(bridge.report_worker_failed(w));
  REQUIRE(bridge.backend_state(c) == BackendState::running);
}

TEST_CASE("BE-03 stopped logical context cannot receive backend attachment", "[backend][regression]") {
  Supervisor s; ExecutionBindings b{s}; BackendLifecycleBridge bridge{s, b};
  auto d = child(s);
  auto c = context(b, d, ExecutionKind::trusted_in_process);
  REQUIRE(b.stop_context(c));
  REQUIRE_FALSE(bridge.attach_context(c, BackendKind::in_process_thread));
  REQUIRE_FALSE(bridge.backend_state(c).has_value());
}
#endif
