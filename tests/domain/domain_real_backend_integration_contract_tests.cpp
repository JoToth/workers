// v0.5.0-preview.15: real execution integration contract, intentionally RED.
// Unlike the event-only BackendLifecycleBridge, this contract requires a real
// std::thread or a real Linux ProcessWorker to own the backend transitions.
// Never treat a successfully started process as an OS sandbox attestation.
#include <catch2/catch_test_macros.hpp>
#include <Workers/runtime/backend_lifecycle.hpp>
#include <Workers/process/process_worker.hpp>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <functional>
#include <future>
#include <stdexcept>
#include <thread>
#include <vector>

#if __has_include(<Workers/runtime/real_backend_integration.hpp>)
#include <Workers/runtime/real_backend_integration.hpp>
#define WORKERS_REAL_BACKEND_AVAILABLE 1
#else
#define WORKERS_REAL_BACKEND_AVAILABLE 0
#endif

#if WORKERS_REAL_BACKEND_AVAILABLE
namespace {
using namespace Workers::runtime;
using namespace std::chrono_literals;

CapabilitySet delegation() { return CapabilitySet::of({Capability::create_domain}); }
DomainHandle running_domain(Supervisor& s) {
  auto d = s.create_domain(s.root(), delegation());
  REQUIRE(d.has_value());
  REQUIRE(s.start_domain(*d));
  return *d;
}
WorkerHandle running_worker(Supervisor& s, DomainHandle d) {
  auto w = s.attach_worker(d);
  REQUIRE(w.has_value());
  REQUIRE(s.start_worker(*w));
  return *w;
}
ExecutionHandle new_context(ExecutionBindings& b, DomainHandle d, ExecutionKind kind) {
  auto c = b.create_context(d, kind);
  REQUIRE(c.has_value());
  return *c;
}
Workers::process::ProcessSpec child_spec(const char* mode = "echo") {
  Workers::process::ProcessSpec spec; spec.legacy_request_reply = true;
  spec.executable = ECHO_CHILD_PATH;
  spec.arguments = {mode};
  spec.startup_timeout = 250ms;
  spec.shutdown_timeout = 250ms;
  spec.request_timeout = 250ms;
  return spec;
}
} // namespace

// Proposed GREEN API, subject to the tests below:
// RealBackendIntegration(Supervisor&, ExecutionBindings&, BackendLifecycleBridge&)
// bool start_thread(ExecutionHandle, WorkerHandle, std::function<void()> task)
// bool start_process(ExecutionHandle, WorkerHandle, const process::ProcessSpec&)
// bool wait(ExecutionHandle) -- join/observe the real backend and reconcile it
// bool stop(ExecutionHandle) -- bounded graceful stop, then owned cleanup
// process::Response request(ExecutionHandle, process::ByteBuffer)

TEST_CASE("REAL-01 actual in-process work executes and reports backend completion", "[real-backend][red]") {
  Supervisor s; ExecutionBindings b{s}; BackendLifecycleBridge bridge{s,b};
  RealBackendIntegration integration{s,b,bridge};
  auto d = running_domain(s); auto w = running_worker(s,d);
  auto c = new_context(b,d,ExecutionKind::trusted_in_process);
  std::atomic<int> calls{0};
  REQUIRE(integration.start_thread(c,w,[&]{ calls.fetch_add(1); }));
  REQUIRE(integration.wait(c));
  REQUIRE(calls.load() == 1);
  REQUIRE(bridge.backend_state(c) == BackendState::stopped);
  REQUIRE_FALSE(b.context_of(w).has_value());
}
TEST_CASE("REAL-01 thread start reaches READY from backend not caller", "[real-backend][red]") {
  Supervisor s; ExecutionBindings b{s}; BackendLifecycleBridge bridge{s,b};
  RealBackendIntegration integration{s,b,bridge}; auto d=running_domain(s);
  auto w=running_worker(s,d); auto c=new_context(b,d,ExecutionKind::trusted_in_process);
  std::promise<void> signal; auto finished=signal.get_future();
  REQUIRE(integration.start_thread(c,w,[&]{ signal.set_value(); }));
  REQUIRE(finished.wait_for(500ms) == std::future_status::ready);
  REQUIRE(integration.wait(c));
  REQUIRE(bridge.backend_state(c) == BackendState::stopped);
}
TEST_CASE("REAL-01 real ProcessWorker READY creates running logical backend", "[real-backend][red]") {
  Supervisor s; ExecutionBindings b{s}; BackendLifecycleBridge bridge{s,b};
  RealBackendIntegration integration{s,b,bridge}; auto d=running_domain(s);
  auto w=running_worker(s,d); auto c=new_context(b,d,ExecutionKind::externally_managed_process);
  REQUIRE(integration.start_process(c,w,child_spec()));
  REQUIRE(bridge.backend_state(c) == BackendState::running);
  REQUIRE_FALSE(b.is_os_isolation_verified(c));
  REQUIRE(integration.stop(c));
}
TEST_CASE("REAL-01 actual process IPC echoes binary payload", "[real-backend][red]") {
  Supervisor s; ExecutionBindings b{s}; BackendLifecycleBridge bridge{s,b};
  RealBackendIntegration integration{s,b,bridge}; auto d=running_domain(s);
  auto w=running_worker(s,d); auto c=new_context(b,d,ExecutionKind::externally_managed_process);
  REQUIRE(integration.start_process(c,w,child_spec()));
  Workers::process::ByteBuffer payload{std::byte{0x00},std::byte{0xff},std::byte{0x7f}};
  const auto response=integration.request(c,payload);
  REQUIRE(static_cast<bool>(response.status));
  REQUIRE(response.payload == payload);
  REQUIRE(integration.stop(c));
}
TEST_CASE("REAL-02 failed executable cannot report running or retain binding", "[real-backend][red]") {
  Supervisor s; ExecutionBindings b{s}; BackendLifecycleBridge bridge{s,b};
  RealBackendIntegration integration{s,b,bridge}; auto d=running_domain(s);
  auto w=running_worker(s,d); auto c=new_context(b,d,ExecutionKind::externally_managed_process);
  auto spec=child_spec(); spec.executable="/workers/intentionally/nonexistent/exec";
  REQUIRE_FALSE(integration.start_process(c,w,spec));
  REQUIRE(bridge.backend_state(c) == BackendState::failed);
  REQUIRE_FALSE(b.context_of(w).has_value());
  REQUIRE(s.worker_state(w) == WorkerLifecycleState::failed);
}
TEST_CASE("REAL-02 READY timeout fails closed and invalidates context", "[real-backend][red]") {
  Supervisor s; ExecutionBindings b{s}; BackendLifecycleBridge bridge{s,b};
  RealBackendIntegration integration{s,b,bridge}; auto d=running_domain(s);
  auto w=running_worker(s,d); auto c=new_context(b,d,ExecutionKind::externally_managed_process);
  auto spec=child_spec("no-ready"); spec.startup_timeout=30ms;
  REQUIRE_FALSE(integration.start_process(c,w,spec));
  REQUIRE(bridge.backend_state(c) == BackendState::failed);
  REQUIRE_FALSE(b.context_of(w).has_value());
}
TEST_CASE("REAL-02 thread task exception fails worker without killing sibling", "[real-backend][red]") {
  Supervisor s; ExecutionBindings b{s}; BackendLifecycleBridge bridge{s,b};
  RealBackendIntegration integration{s,b,bridge}; auto d=running_domain(s);
  auto bad=running_worker(s,d); auto sibling=running_worker(s,d);
  auto c=new_context(b,d,ExecutionKind::trusted_in_process);
  REQUIRE(b.bind_worker(sibling,c));
  REQUIRE(integration.start_thread(c,bad,[]{ throw 7; }));
  REQUIRE(integration.wait(c));
  REQUIRE(s.worker_state(bad) == WorkerLifecycleState::failed);
  REQUIRE(s.worker_state(sibling) == WorkerLifecycleState::running);
}
TEST_CASE("REAL-02 actual child exit is reconciled as boundary loss", "[real-backend][red]") {
  Supervisor s; ExecutionBindings b{s}; BackendLifecycleBridge bridge{s,b};
  RealBackendIntegration integration{s,b,bridge}; auto d=running_domain(s);
  auto w=running_worker(s,d); auto c=new_context(b,d,ExecutionKind::externally_managed_process);
  REQUIRE(integration.start_process(c,w,child_spec("exit-after-ready")));
  REQUIRE(integration.wait(c));
  REQUIRE(bridge.backend_state(c) == BackendState::failed);
  REQUIRE(s.worker_state(w) == WorkerLifecycleState::failed);
  REQUIRE_FALSE(b.context_of(w).has_value());
}
TEST_CASE("REAL-03 graceful process shutdown reclaims backend and claims", "[real-backend][red]") {
  Supervisor s; ExecutionBindings b{s}; BackendLifecycleBridge bridge{s,b};
  RealBackendIntegration integration{s,b,bridge}; auto d=running_domain(s);
  auto w=running_worker(s,d); auto c=new_context(b,d,ExecutionKind::externally_managed_process);
  REQUIRE(integration.start_process(c,w,child_spec()));
  REQUIRE(integration.stop(c));
  REQUIRE(bridge.backend_state(c) == BackendState::stopped);
  REQUIRE_FALSE(b.context_of(w).has_value());
  REQUIRE_FALSE(integration.stop(c));
}
TEST_CASE("REAL-03 duplicate launches and backend-kind mismatches reject", "[real-backend][red]") {
  Supervisor s; ExecutionBindings b{s}; BackendLifecycleBridge bridge{s,b};
  RealBackendIntegration integration{s,b,bridge}; auto d=running_domain(s);
  auto w=running_worker(s,d); auto c=new_context(b,d,ExecutionKind::trusted_in_process);
  REQUIRE_FALSE(integration.start_process(c,w,child_spec()));
  REQUIRE(integration.start_thread(c,w,[]{}));
  REQUIRE_FALSE(integration.start_thread(c,w,[]{}));
  REQUIRE(integration.wait(c));
}
TEST_CASE("REAL-03 domain shutdown wins over late backend activation", "[real-backend][red]") {
  Supervisor s; ExecutionBindings b{s}; BackendLifecycleBridge bridge{s,b};
  RealBackendIntegration integration{s,b,bridge}; auto d=running_domain(s);
  auto w=running_worker(s,d); auto c=new_context(b,d,ExecutionKind::trusted_in_process);
  REQUIRE(s.stop_domain(d));
  REQUIRE_FALSE(integration.start_thread(c,w,[]{}));
  REQUIRE_FALSE(b.context_of(w).has_value());
}
TEST_CASE("REAL-03 concurrent launch admits a single concrete backend", "[real-backend][red]") {
  Supervisor s; ExecutionBindings b{s}; BackendLifecycleBridge bridge{s,b};
  RealBackendIntegration integration{s,b,bridge}; auto d=running_domain(s);
  auto w=running_worker(s,d); auto c=new_context(b,d,ExecutionKind::trusted_in_process);
  std::atomic<bool> go{false}; std::atomic<int> admitted{0};
  auto attempt=[&]{ while(!go.load(std::memory_order_acquire)) std::this_thread::yield();
    if(integration.start_thread(c,w,[]{})) ++admitted; };
  std::thread a(attempt), z(attempt); go.store(true,std::memory_order_release);
  a.join(); z.join(); REQUIRE(admitted.load()==1);
  REQUIRE(integration.wait(c));
}

TEST_CASE("REAL-03 pre-registered context cannot be double-admitted", "[real-backend][coverage]") {
  Supervisor s; ExecutionBindings b{s}; BackendLifecycleBridge bridge{s,b};
  RealBackendIntegration integration{s,b,bridge}; auto d=running_domain(s);
  auto w=running_worker(s,d); auto c=new_context(b,d,ExecutionKind::trusted_in_process);
  REQUIRE(bridge.attach_context(c,BackendKind::in_process_thread));
  REQUIRE_FALSE(integration.start_thread(c,w,[]{}));
  REQUIRE_FALSE(b.context_of(w).has_value());
}
TEST_CASE("REAL-03 request without process and bounded wait of running child reject", "[real-backend][coverage]") {
  Supervisor s; ExecutionBindings b{s}; BackendLifecycleBridge bridge{s,b};
  RealBackendIntegration integration{s,b,bridge}; auto d=running_domain(s);
  auto w=running_worker(s,d); auto c=new_context(b,d,ExecutionKind::externally_managed_process);
  REQUIRE_FALSE(static_cast<bool>(integration.request(c,{}).status));
  REQUIRE(integration.start_process(c,w,child_spec()));
  REQUIRE_FALSE(integration.wait(c));
  REQUIRE(integration.stop(c));
}
TEST_CASE("REAL-03 supervisor shutdown during real process handshake wins", "[real-backend][coverage]") {
  Supervisor s; ExecutionBindings b{s}; BackendLifecycleBridge bridge{s,b};
  RealBackendIntegration integration{s,b,bridge}; auto d=running_domain(s);
  auto w=running_worker(s,d); auto c=new_context(b,d,ExecutionKind::externally_managed_process);
  std::atomic<bool> launched{true};
  // The delayed child needs enough READY time under gcov/ASan instrumentation.
  // A 250ms startup deadline can expire before report_started(), spuriously
  // bypassing the post-READY shutdown/reap path this test must cover.
  auto spec = child_spec("delayed-ready");
  spec.startup_timeout = 2000ms;
  std::thread t([&]{ launched.store(integration.start_process(c,w,spec)); });
  auto deadline=std::chrono::steady_clock::now()+500ms;
  while(!b.context_of(w).has_value() && std::chrono::steady_clock::now()<deadline)
    std::this_thread::yield();
  REQUIRE(b.context_of(w).has_value());
  REQUIRE(s.stop_domain(d));
  t.join();
  REQUIRE_FALSE(launched.load());
  REQUIRE_FALSE(b.context_of(w).has_value());
}
#if defined(WORKERS_REAL_BACKEND_COVERAGE_FAULT_CASES)
extern "C" void workers_real_backend_coverage_reject_next_ready();
TEST_CASE("REAL-COV post-READY lifecycle rejection shuts down started process", "[real-backend][coverage]") {
  Supervisor s; ExecutionBindings b{s}; BackendLifecycleBridge bridge{s,b};
  RealBackendIntegration integration{s,b,bridge}; auto d=running_domain(s);
  auto w=running_worker(s,d); auto c=new_context(b,d,ExecutionKind::externally_managed_process);
  workers_real_backend_coverage_reject_next_ready();
  REQUIRE_FALSE(integration.start_process(c,w,child_spec()));
  REQUIRE(bridge.backend_state(c) == BackendState::failed);
  REQUIRE_FALSE(b.context_of(w).has_value());
}
#endif
TEST_CASE("REAL-02 thread launch exception fails closed and frees global claim", "[real-backend][coverage]") {
  Supervisor s; ExecutionBindings b{s}; BackendLifecycleBridge bridge{s,b};
  RealBackendIntegration integration{s,b,bridge,[](std::function<void()>) -> std::thread {
    throw std::runtime_error("injected thread launcher failure");
  }};
  auto d=running_domain(s); auto w=running_worker(s,d);
  auto c=new_context(b,d,ExecutionKind::trusted_in_process);
  REQUIRE_FALSE(integration.start_thread(c,w,[]{}));
  REQUIRE(bridge.backend_state(c) == BackendState::failed);
  REQUIRE_FALSE(b.context_of(w).has_value());
}
#else
#define REAL_RED_CASE(title, explanation) TEST_CASE(title, "[real-backend][red]") { FAIL(explanation); }
REAL_RED_CASE("REAL-01 actual in-process work executes and reports backend completion", "RED REAL-01: real thread execution adapter is absent")
REAL_RED_CASE("REAL-01 thread start reaches READY from backend not caller", "RED REAL-01: observed thread READY and join are absent")
REAL_RED_CASE("REAL-01 real ProcessWorker READY creates running logical backend", "RED REAL-01: real Linux process launch is not connected to bridge")
REAL_RED_CASE("REAL-01 actual process IPC echoes binary payload", "RED REAL-01: real ProcessWorker IPC bridge is absent")
REAL_RED_CASE("REAL-02 failed executable cannot report running or retain binding", "RED REAL-02: real exec failure is not reconciled")
REAL_RED_CASE("REAL-02 READY timeout fails closed and invalidates context", "RED REAL-02: process startup timeout is not reconciled")
REAL_RED_CASE("REAL-02 thread task exception fails worker without killing sibling", "RED REAL-02: task exception does not reach supervisor")
REAL_RED_CASE("REAL-02 actual child exit is reconciled as boundary loss", "RED REAL-02: actual process exit is not propagated")
REAL_RED_CASE("REAL-03 graceful process shutdown reclaims backend and claims", "RED REAL-03: concrete process stop and logical cleanup not integrated")
REAL_RED_CASE("REAL-03 duplicate launches and backend-kind mismatches reject", "RED REAL-03: backend launch admission not coordinated")
REAL_RED_CASE("REAL-03 domain shutdown wins over late backend activation", "RED REAL-03: real launch and supervisor teardown not coordinated")
REAL_RED_CASE("REAL-03 concurrent launch admits a single concrete backend", "RED REAL-03: concurrent launch arbitration is absent")
#undef REAL_RED_CASE
#endif
