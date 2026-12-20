// Workers v0.5.0-preview.11 — Supervisor-wide execution binding coordination RED.
// These are real behavioral assertions against the existing public C++20 API,
// not unconditional FAIL placeholders or tests of an imagined API.
// A worker must have at most one active context ACROSS ALL registries attached
// to the same Supervisor. OS process/sandbox isolation is out of scope.

#include <catch2/catch_test_macros.hpp>
#include <Workers/runtime/execution_bindings.hpp>

#include <atomic>
#include <cstddef>
#include <memory>
#include <thread>
#include <vector>

namespace {
using namespace Workers::runtime;

DomainHandle child(Supervisor& s) {
  auto d = s.create_domain(s.root(), CapabilitySet::of({Capability::create_domain}));
  REQUIRE(d.has_value());
  REQUIRE(s.start_domain(*d));
  return *d;
}

WorkerHandle worker(Supervisor& s, DomainHandle domain) {
  auto w = s.attach_worker(domain);
  REQUIRE(w.has_value());
  REQUIRE(s.start_worker(*w));
  return *w;
}

ExecutionHandle context(ExecutionBindings& b, DomainHandle domain,
                        ExecutionKind kind = ExecutionKind::trusted_in_process) {
  auto c = b.create_context(domain, kind);
  REQUIRE(c.has_value());
  return *c;
}
}

TEST_CASE("COORD-01 two registries sharing one supervisor reject a second owner", "[coordination][red]") {
  Supervisor s;
  ExecutionBindings a{s}, b{s};
  auto d = child(s);
  auto w = worker(s, d);
  auto ca = context(a, d), cb = context(b, d);
  REQUIRE(a.bind_worker(w, ca));
  REQUIRE_FALSE(b.bind_worker(w, cb));
  REQUIRE(a.context_of(w) == ca);
  REQUIRE_FALSE(b.context_of(w).has_value());
}

TEST_CASE("COORD-01 first admitted registry is not privileged by construction order", "[coordination][red]") {
  Supervisor s;
  ExecutionBindings a{s}, b{s};
  auto d = child(s);
  auto w = worker(s, d);
  auto ca = context(a, d), cb = context(b, d);
  REQUIRE(b.bind_worker(w, cb));
  REQUIRE_FALSE(a.bind_worker(w, ca));
  REQUIRE(b.context_of(w) == cb);
}

TEST_CASE("COORD-01 declared external-process kind cannot bypass global binding", "[coordination][red]") {
  Supervisor s;
  ExecutionBindings a{s}, b{s};
  auto d = child(s);
  auto w = worker(s, d);
  auto ca = context(a, d);
  auto cb = context(b, d, ExecutionKind::externally_managed_process);
  REQUIRE(a.bind_worker(w, ca));
  REQUIRE_FALSE(b.bind_worker(w, cb));
  REQUIRE_FALSE(b.is_os_isolation_verified(cb));
}

TEST_CASE("COORD-01 independent workers may occupy different registries but not both", "[coordination][red]") {
  Supervisor s;
  ExecutionBindings a{s}, b{s};
  auto d = child(s);
  auto wa = worker(s, d), wb = worker(s, d);
  auto ca = context(a, d), cb = context(b, d);
  REQUIRE(a.bind_worker(wa, ca));
  REQUIRE(b.bind_worker(wb, cb));
  REQUIRE_FALSE(b.bind_worker(wa, cb));
  REQUIRE_FALSE(a.bind_worker(wb, ca));
}

TEST_CASE("COORD-01 independent sibling domains still share supervisor-wide admission", "[coordination][red]") {
  Supervisor s;
  ExecutionBindings a{s}, b{s};
  auto da = child(s), db = child(s);
  auto wa = worker(s, da), wb = worker(s, db);
  auto ca = context(a, da), cb = context(b, da);
  auto sibling = context(b, db);
  REQUIRE(a.bind_worker(wa, ca));
  REQUIRE(b.bind_worker(wb, sibling));
  REQUIRE_FALSE(b.bind_worker(wa, cb));
  REQUIRE_FALSE(a.bind_worker(wb, ca)); // cross-domain rejection still holds
}

TEST_CASE("COORD-02 explicit unbind releases the supervisor-wide reservation", "[coordination][red]") {
  Supervisor s;
  ExecutionBindings a{s}, b{s};
  auto d = child(s);
  auto w = worker(s, d);
  auto ca = context(a, d), cb = context(b, d);
  REQUIRE(a.bind_worker(w, ca));
  REQUIRE_FALSE(b.bind_worker(w, cb));
  REQUIRE(a.unbind_worker(w));
  REQUIRE(b.bind_worker(w, cb));
  REQUIRE_FALSE(a.bind_worker(w, ca));
  REQUIRE(s.is_worker_live(w));
}

TEST_CASE("COORD-02 stopping a context releases its exclusive binding", "[coordination][red]") {
  Supervisor s;
  ExecutionBindings a{s}, b{s};
  auto d = child(s);
  auto w = worker(s, d);
  auto ca = context(a, d), cb = context(b, d);
  REQUIRE(a.bind_worker(w, ca));
  REQUIRE_FALSE(b.bind_worker(w, cb));
  REQUIRE(a.stop_context(ca));
  REQUIRE(s.worker_state(w) == WorkerLifecycleState::stopped);
  REQUIRE_FALSE(b.bind_worker(w, cb)); // stopped worker must not be resurrected
}

TEST_CASE("COORD-02 boundary loss cannot leave a second live registry membership", "[coordination][red]") {
  Supervisor s;
  ExecutionBindings a{s}, b{s};
  auto d = child(s);
  auto w = worker(s, d);
  auto ca = context(a, d), cb = context(b, d);
  REQUIRE(a.bind_worker(w, ca));
  REQUIRE_FALSE(b.bind_worker(w, cb));
  REQUIRE(a.fail_context(ca, ExecutionFailure::boundary_lost));
  REQUIRE(s.worker_state(w) == WorkerLifecycleState::failed);
  REQUIRE_FALSE(b.context_of(w).has_value());
}

TEST_CASE("COORD-02 worker stop invalidates all admission opportunities", "[coordination][red]") {
  Supervisor s;
  ExecutionBindings a{s}, b{s};
  auto d = child(s);
  auto w = worker(s, d);
  auto ca = context(a, d), cb = context(b, d);
  REQUIRE(a.bind_worker(w, ca));
  REQUIRE_FALSE(b.bind_worker(w, cb));
  REQUIRE(s.stop_worker(w));
  REQUIRE_FALSE(a.context_of(w).has_value());
  REQUIRE_FALSE(b.bind_worker(w, cb));
}

TEST_CASE("COORD-02 subtree termination is terminal in every registry", "[coordination][red]") {
  Supervisor s;
  ExecutionBindings a{s}, b{s};
  auto d = child(s);
  auto w = worker(s, d);
  auto ca = context(a, d), cb = context(b, d);
  REQUIRE(a.bind_worker(w, ca));
  REQUIRE_FALSE(b.bind_worker(w, cb));
  REQUIRE(s.stop_domain(d));
  REQUIRE(a.context_state(ca) == ExecutionState::stopped);
  REQUIRE(b.context_state(cb) == ExecutionState::stopped);
  REQUIRE_FALSE(a.context_of(w).has_value());
  REQUIRE_FALSE(b.bind_worker(w, cb));
}

TEST_CASE("COORD-03 concurrent admission across two registries has one winner", "[coordination][red]") {
  Supervisor s;
  ExecutionBindings a{s}, b{s};
  auto d = child(s);
  auto w = worker(s, d);
  auto ca = context(a, d), cb = context(b, d);
  std::atomic<bool> go{false};
  std::atomic<int> admitted{0};
  std::thread t1([&] {
    while (!go.load(std::memory_order_acquire)) std::this_thread::yield();
    if (a.bind_worker(w, ca)) admitted.fetch_add(1);
  });
  std::thread t2([&] {
    while (!go.load(std::memory_order_acquire)) std::this_thread::yield();
    if (b.bind_worker(w, cb)) admitted.fetch_add(1);
  });
  go.store(true, std::memory_order_release);
  t1.join();
  t2.join();
  REQUIRE(admitted.load() == 1);
  REQUIRE(a.bound_workers(ca).size() + b.bound_workers(cb).size() == 1);
}

TEST_CASE("COORD-03 many registries racing for one worker have one global winner", "[coordination][red]") {
  Supervisor s;
  constexpr std::size_t count = 12;
  auto d = child(s);
  auto w = worker(s, d);
  std::vector<std::unique_ptr<ExecutionBindings>> registries;
  std::vector<ExecutionHandle> contexts;
  for (std::size_t i = 0; i < count; ++i) {
    registries.push_back(std::make_unique<ExecutionBindings>(s));
    contexts.push_back(context(*registries.back(), d));
  }
  std::atomic<bool> go{false};
  std::atomic<int> admitted{0};
  std::vector<std::thread> threads;
  for (std::size_t i = 0; i < count; ++i) {
    threads.emplace_back([&, i] {
      while (!go.load(std::memory_order_acquire)) std::this_thread::yield();
      if (registries[i]->bind_worker(w, contexts[i])) admitted.fetch_add(1);
    });
  }
  go.store(true, std::memory_order_release);
  for (auto& t : threads) t.join();
  REQUIRE(admitted.load() == 1);
  std::size_t observed = 0;
  for (std::size_t i = 0; i < count; ++i)
    observed += registries[i]->bound_workers(contexts[i]).size();
  REQUIRE(observed == 1);
}

// GREEN guardrails: existing supervisor identity scoping and normal single-
// registry reconciliation must remain intact while global admission is fixed.
TEST_CASE("COORD-BASELINE foreign supervisors cannot exchange worker handles", "[coordination][baseline]") {
  Supervisor a, b;
  ExecutionBindings left{a}, right{b};
  auto da = child(a), db = child(b);
  auto wa = worker(a, da), wb = worker(b, db);
  auto ca = context(left, da), cb = context(right, db);
  REQUIRE(left.bind_worker(wa, ca));
  REQUIRE(right.bind_worker(wb, cb));
  REQUIRE_FALSE(right.bind_worker(wa, cb));
  REQUIRE_FALSE(left.bind_worker(wb, ca));
  REQUIRE(left.context_of(wa) == ca);
  REQUIRE(right.context_of(wb) == cb);
}

TEST_CASE("COORD-BASELINE stopped workers are reconciled in their local registry", "[coordination][baseline]") {
  Supervisor s;
  ExecutionBindings b{s};
  auto d = child(s);
  auto w = worker(s, d);
  auto c = context(b, d);
  REQUIRE(b.bind_worker(w, c));
  REQUIRE(s.stop_worker(w));
  REQUIRE_FALSE(b.context_of(w).has_value());
  REQUIRE(b.bound_workers(c).empty());
  REQUIRE(b.context_state(c) == ExecutionState::active);
}

TEST_CASE("COORD-GREEN destroying a registry releases only its own claims", "[coordination][green]") {
  Supervisor s;
  auto d = child(s);
  auto wa = worker(s, d), wb = worker(s, d);
  ExecutionBindings survivor{s};
  auto survivor_context = context(survivor, d);
  REQUIRE(survivor.bind_worker(wb, survivor_context));
  {
    ExecutionBindings temporary{s};
    auto temporary_context = context(temporary, d);
    REQUIRE(temporary.bind_worker(wa, temporary_context));
    REQUIRE_FALSE(survivor.bind_worker(wa, survivor_context));
  }
  REQUIRE(survivor.bind_worker(wa, survivor_context));
  REQUIRE(survivor.context_of(wb) == survivor_context);
  REQUIRE(survivor.context_of(wa) == survivor_context);
}

TEST_CASE("COORD-GREEN failed competing admission does not release winner claim", "[coordination][green]") {
  Supervisor s;
  ExecutionBindings first{s}, second{s};
  auto d = child(s);
  auto w = worker(s, d);
  auto ca = context(first, d), cb = context(second, d);
  REQUIRE(first.bind_worker(w, ca));
  REQUIRE_FALSE(second.bind_worker(w, cb));
  REQUIRE_FALSE(second.unbind_worker(w));
  REQUIRE_FALSE(second.bind_worker(w, cb));
  REQUIRE(first.context_of(w) == ca);
  REQUIRE(first.unbind_worker(w));
  REQUIRE(second.bind_worker(w, cb));
}

TEST_CASE("COORD-GREEN external worker failure revokes reservation globally", "[coordination][green]") {
  Supervisor s;
  ExecutionBindings first{s}, second{s};
  auto d = child(s);
  auto w = worker(s, d);
  auto ca = context(first, d), cb = context(second, d);
  REQUIRE(first.bind_worker(w, ca));
  REQUIRE(s.fail_worker(w, FailureReason::task_failed));
  REQUIRE_FALSE(first.context_of(w).has_value());
  REQUIRE_FALSE(second.bind_worker(w, cb));
  REQUIRE(first.bound_workers(ca).empty());
}
