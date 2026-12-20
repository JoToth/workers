#include <catch2/catch_test_macros.hpp>
#include <Workers/runtime/process_message_admission.hpp>
#include <Workers/runtime/process_pool_domain_lifecycle.hpp>
#include <array>
#include <stdexcept>
#include <chrono>
#include <future>
#include <csignal>
#include <thread>

namespace {
using namespace Workers::runtime;
using Workers::Queue::Message;
using Workers::process::ProcessSpec;
using Workers::process::ProcessWorker;
using C = Capability;
struct Sessions {
  DomainTree tree;
  DomainHandle a = tree.create_child(tree.root()).value();
  DomainHandle b = tree.create_child(tree.root()).value();
  DomainHandle target = tree.create_child(tree.root()).value();
  WorkerHandle aw = tree.attach_worker(a).value();
  WorkerHandle bw = tree.attach_worker(b).value();
  std::vector<MessageRoute> routes{{a,target},{b,target}};
};
ProcessSpec spec(const char* mode) {
  ProcessSpec result; result.legacy_request_reply = true;
  result.executable = ECHO_CHILD_PATH;
  result.arguments = {mode};
  return result;
}
constexpr std::array request{std::byte{0},std::byte{255},std::byte{42}};
const std::vector<std::uint8_t> expected_body{0,255,42};
void expect_denied(ProcessMessageAdmission& adapter, DomainHandle target) {
  int calls = 0;
  const bool delivered = adapter.request_and_deliver(target, "topic", request,
      [&](const MessageIdentity&, const Message&) { ++calls; });
  REQUIRE(calls == 0);
  REQUIRE_FALSE(delivered);
}
}
TEST_CASE("Process messaging binds each real child channel to its host identity", "[message][process][identity]") {
  Sessions s;
  ProcessWorker a(spec("message-identity-a")), b(spec("message-identity-b"));
  REQUIRE(a.start()); REQUIRE(b.start());
  ProcessMessageAdmission first(s.tree, a, {s.a,s.aw}, 1, s.routes);
  ProcessMessageAdmission second(s.tree, b, {s.b,s.bw}, 2, s.routes);
  int calls = 0;
  auto check = [&](MessageIdentity expected, ProcessMessageAdmission& adapter) {
    REQUIRE(adapter.request_and_deliver(s.target, std::string("t\0x",3), request,
        [&](const MessageIdentity& sender, const Message& msg) {
          ++calls;
          REQUIRE(sender.domain == expected.domain);
          REQUIRE(sender.worker == expected.worker);
          REQUIRE(msg.topic == std::string("t\0x",3));
          REQUIRE(msg.body == expected_body);
        }));
  };
  check({s.a,s.aw},first); check({s.b,s.bw},second);
  REQUIRE(calls == 2);
}
TEST_CASE("Process messaging rejects a child claiming another authorized session tag", "[message][process][identity]") {
  Sessions s;
  ProcessWorker child(spec("message-identity-b"));
  REQUIRE(child.start());
  ProcessMessageAdmission adapter(s.tree, child, {s.a,s.aw}, 1, s.routes);
  expect_denied(adapter,s.target);
}
TEST_CASE("Process messaging rejects a child claiming the first session from the second", "[message][process][identity]") {
  Sessions s;
  ProcessWorker child(spec("message-identity-a"));
  REQUIRE(child.start());
  ProcessMessageAdmission adapter(s.tree, child, {s.b,s.bw}, 2, s.routes);
  expect_denied(adapter,s.target);
}
TEST_CASE("Process messaging a matching tag does not grant send authority", "[message][process][identity]") {
  Sessions s;
  REQUIRE(s.tree.revoke_capability(s.a,C::message_send));
  ProcessWorker child(spec("message-identity-a"));
  REQUIRE(child.start());
  ProcessMessageAdmission adapter(s.tree, child, {s.a,s.aw}, 1, s.routes);
  expect_denied(adapter,s.target);
}
TEST_CASE("Process messaging rejects a mismatched logical host binding", "[message][process][identity]") {
  Sessions s;
  ProcessWorker child(spec("message-identity-a"));
  REQUIRE(child.start());
  ProcessMessageAdmission adapter(s.tree, child, {s.a,s.bw}, 1, s.routes);
  expect_denied(adapter,s.target);
}
TEST_CASE("Process messaging rejects missing route and revoked receiver", "[message][process][identity]") {
  Sessions s;
  ProcessWorker child(spec("message-identity-a"));
  REQUIRE(child.start());
  ProcessMessageAdmission no_route(s.tree, child, {s.a,s.aw}, 1);
  expect_denied(no_route,s.target);
  ProcessMessageAdmission routed(s.tree, child, {s.a,s.aw}, 1, s.routes);
  REQUIRE(s.tree.revoke_capability(s.target,C::message_receive));
  expect_denied(routed,s.target);
}
TEST_CASE("Process messaging rejects unavailable channel and empty callback", "[message][process][identity]") {
  Sessions s;
  ProcessWorker child(spec("message-identity-a"));
  ProcessMessageAdmission adapter(s.tree, child, {s.a,s.aw}, 1, s.routes);
  expect_denied(adapter,s.target);
  REQUIRE(child.start());
  REQUIRE_FALSE(adapter.request_and_deliver(s.target,"topic",request,{}));
  REQUIRE(child.shutdown());
  expect_denied(adapter,s.target);
}
TEST_CASE("Process messaging rejects response lacking the identity field", "[message][process][identity]") {
  Sessions s;
  ProcessWorker child(spec("echo"));
  REQUIRE(child.start());
  ProcessMessageAdmission adapter(s.tree, child, {s.a,s.aw}, 1, s.routes);
  int calls = 0;
  REQUIRE_FALSE(adapter.request_and_deliver(s.target,"topic",{},
      [&](const MessageIdentity&,const Message&) { ++calls; }));
  REQUIRE(calls == 0);
}
TEST_CASE("Process messaging propagates callback exceptions and keeps channel usable", "[message][process][identity]") {
  Sessions s;
  ProcessWorker child(spec("message-identity-a"));
  REQUIRE(child.start());
  ProcessMessageAdmission adapter(s.tree, child, {s.a,s.aw}, 1, s.routes);
  bool caught = false;
  int calls = 0;
  try {
    (void)adapter.request_and_deliver(s.target,"topic",request,
        [&](const MessageIdentity&,const Message&) { ++calls; throw std::runtime_error("process callback"); });
  } catch (const std::runtime_error& e) { caught = std::string(e.what()) == "process callback"; }
  REQUIRE(caught);
  REQUIRE(calls == 1);
  REQUIRE(adapter.request_and_deliver(s.target,"topic",request,
      [&](const MessageIdentity&,const Message&) { ++calls; }));
  REQUIRE(calls == 2);
}

// Slice 12: the raw echo child returns these exact bytes as its IPC response.
// This encoder is deliberately independent of the production decoder.
namespace {
using Bytes = Workers::process::ByteBuffer;
constexpr std::size_t envelope_body_limit = 64 * 1024;
Bytes envelope(std::uint8_t tag, std::uint8_t version, std::uint32_t declared,
               const Bytes& body = {}) {
  Bytes bytes{std::byte{tag}, std::byte{version}};
  for (unsigned shift = 0; shift < 32; shift += 8)
    bytes.push_back(static_cast<std::byte>((declared >> shift) & 0xffu));
  bytes.insert(bytes.end(), body.begin(), body.end());
  return bytes;
}
void expect_envelope_denied(const Bytes& bytes) {
  Sessions s;
  ProcessWorker child(spec("echo"));
  REQUIRE(child.start());
  ProcessMessageAdmission adapter(s.tree, child, {s.a,s.aw}, 1, s.routes);
  int calls = 0;
  const auto delivered = adapter.request_and_deliver(s.target, "topic", bytes,
      [&](const MessageIdentity&, const Message&) { ++calls; });
  REQUIRE(calls == 0);
  REQUIRE_FALSE(delivered);
  // Inner envelope errors are local rejections, not a poisoned IPC channel.
  REQUIRE(adapter.request_and_deliver(s.target, "topic", envelope(1,1,1,{std::byte{42}}),
      [&](const MessageIdentity& sender, const Message& msg) {
        ++calls;
        REQUIRE(sender.domain == s.a);
        REQUIRE(sender.worker == s.aw);
        REQUIRE(msg.body == std::vector<std::uint8_t>{42});
      }));
  REQUIRE(calls == 1);
}
}
TEST_CASE("Process envelope preserves exact empty and maximum-sized bodies", "[message][process][envelope]") {
  Sessions s;
  ProcessWorker child(spec("echo"));
  REQUIRE(child.start());
  ProcessMessageAdmission adapter(s.tree, child, {s.a,s.aw}, 1, s.routes);
  int calls = 0;
  for (const auto size : {std::size_t{0}, envelope_body_limit}) {
    Bytes body(size, std::byte{255});
    if (!body.empty()) body.front() = std::byte{0};
    const auto bytes = envelope(1,1,static_cast<std::uint32_t>(size),body);
    REQUIRE(adapter.request_and_deliver(s.target,std::string("t\0x",3),bytes,
        [&](const MessageIdentity& sender,const Message& msg) {
          ++calls;
          REQUIRE(sender.domain == s.a);
          REQUIRE(sender.worker == s.aw);
          REQUIRE(msg.topic == std::string("t\0x",3));
          REQUIRE(msg.body.size() == size);
          for (std::size_t i = 0; i < size; ++i)
            if (msg.body[i] != std::to_integer<std::uint8_t>(body[i])) FAIL("body mismatch");
        }));
  }
  REQUIRE(calls == 2);
}
TEST_CASE("Process envelope refuses a legacy tag-only response", "[message][process][envelope]") {
  expect_envelope_denied({std::byte{1}});
}
TEST_CASE("Process envelope refuses a partial length field", "[message][process][envelope]") {
  expect_envelope_denied({std::byte{1},std::byte{1},std::byte{0},std::byte{0},std::byte{0}});
}
TEST_CASE("Process envelope refuses unsupported versions", "[message][process][envelope]") {
  expect_envelope_denied(envelope(1,2,1,{std::byte{42}}));
}
TEST_CASE("Process envelope refuses a truncated declared body", "[message][process][envelope]") {
  expect_envelope_denied(envelope(1,1,3,{std::byte{42},std::byte{0}}));
}
TEST_CASE("Process envelope refuses trailing bytes beyond the declared body", "[message][process][envelope]") {
  expect_envelope_denied(envelope(1,1,1,{std::byte{42},std::byte{0}}));
}
TEST_CASE("Process envelope refuses huge declared lengths without allocation", "[message][process][envelope]") {
  expect_envelope_denied(envelope(1,1,UINT32_MAX));
}
TEST_CASE("Process envelope refuses a complete body exceeding its own limit", "[message][process][envelope]") {
  const Bytes body(envelope_body_limit+1,std::byte{42});
  expect_envelope_denied(envelope(1,1,static_cast<std::uint32_t>(body.size()),body));
}
TEST_CASE("Process envelope version and length cannot legitimize a foreign tag", "[message][process][envelope]") {
  expect_envelope_denied(envelope(2,1,1,{std::byte{42}}));
}
TEST_CASE("Process envelope refuses an oversized outer IPC response", "[message][process][envelope]") {
  Sessions s;
  auto limited = spec("message-identity-a");
  limited.max_frame_size = 8; // request fits; its six-byte response header does not
  ProcessWorker child(limited);
  REQUIRE(child.start());
  ProcessMessageAdmission adapter(s.tree, child, {s.a,s.aw}, 1, s.routes);
  expect_denied(adapter,s.target);
}

// Slice 13: a trusted binding is to one actual pool slot lifetime, not a
// reusable slot index or a wire tag. The crash fixture kills only itself.
namespace {
using Workers::process::ProcessPool;
using Workers::process::ErrorCode;
using namespace std::chrono_literals;
struct PoolSessions {
  Sessions s;
  ProcessPool pool{{spec("message-identity-a-crash-on-command"), spec("message-identity-b")}};
  ProcessPoolMessageAdmission bind(std::size_t index = 0) {
    return ProcessPoolMessageAdmission(s.tree, pool, index,
        index == 1 ? MessageIdentity{s.b,s.bw} : MessageIdentity{s.a,s.aw},
        index == 1 ? 2 : 1, s.routes);
  }
  void allowed(ProcessPoolMessageAdmission& adapter, bool second = false) {
    int calls = 0;
    REQUIRE(adapter.request_and_deliver(s.target,"topic",request,
        [&](const MessageIdentity& sender,const Message& msg) {
          ++calls;
          REQUIRE(sender.domain == (second ? s.b : s.a));
          REQUIRE(sender.worker == (second ? s.bw : s.aw));
          REQUIRE(msg.topic == "topic");
          REQUIRE(msg.body == expected_body);
        }));
    REQUIRE(calls == 1);
  }
  void denied(ProcessPoolMessageAdmission& adapter) {
    int calls = 0;
    const auto delivered = adapter.request_and_deliver(s.target,"topic",request,
        [&](const MessageIdentity&,const Message&) { ++calls; });
    REQUIRE(calls == 0);
    REQUIRE_FALSE(delivered);
  }
  void crash(ProcessPoolMessageAdmission& adapter, ProcessPool::SlotHandle old) {
    constexpr std::array command{std::byte{0xcc}};
    int calls = 0;
    REQUIRE_FALSE(adapter.request_and_deliver(s.target,"crash",command,
        [&](const MessageIdentity&,const Message&) { ++calls; }));
    REQUIRE(calls == 0);
    const auto exit = pool.unexpected_exit(old);
    REQUIRE(exit.has_value());
    REQUIRE(exit->signal == SIGKILL);
  }
};
}
TEST_CASE("Pool messaging binds each live slot and preserves exact metadata", "[message][process][generation]") {
  PoolSessions p;
  REQUIRE(p.pool.start());
  auto first = p.bind(); auto second = p.bind(1);
  p.allowed(first); p.allowed(second,true);
}
TEST_CASE("Pool messaging cannot bind an inactive or absent slot", "[message][process][generation]") {
  PoolSessions p;
  auto inactive = p.bind();
  REQUIRE(p.pool.start());
  auto absent = p.bind(2);
  p.denied(inactive); p.denied(absent);
  auto current = p.bind(); p.allowed(current);
  REQUIRE(p.pool.shutdown()); p.denied(current);
}
TEST_CASE("Pool messaging old binding cannot address restarted slot with same tag", "[message][process][generation]") {
  PoolSessions p;
  REQUIRE(p.pool.start());
  auto old = p.bind(); p.allowed(old);
  auto handle = p.pool.slot_handle(0).value();
  REQUIRE(p.pool.shutdown()); REQUIRE(p.pool.start());
  REQUIRE_FALSE(p.pool.is_current(handle));
  auto fresh = p.bind(); p.allowed(fresh);
  p.denied(old);
}
TEST_CASE("Pool messaging crash replacement invalidates only replaced binding", "[message][process][generation]") {
  PoolSessions p;
  REQUIRE(p.pool.start());
  auto old = p.bind(); auto healthy = p.bind(1);
  p.allowed(old); p.allowed(healthy,true);
  auto handle = p.pool.slot_handle(0).value();
  auto other = p.pool.slot_handle(1).value();
  p.crash(old,handle); p.denied(old);
  REQUIRE(p.pool.supervise_once());
  REQUIRE_FALSE(p.pool.is_current(handle));
  REQUIRE(p.pool.is_current(other));
  auto fresh = p.bind(); p.allowed(fresh); p.allowed(healthy,true);
  p.denied(old);
}
TEST_CASE("Pool messaging replacement cannot restore revoked send or receive authority", "[message][process][generation]") {
  PoolSessions p;
  REQUIRE(p.pool.start()); auto old = p.bind();
  p.allowed(old); p.crash(old,p.pool.slot_handle(0).value());
  REQUIRE(p.s.tree.revoke_capability(p.s.a,C::message_send));
  REQUIRE(p.pool.supervise_once()); auto fresh = p.bind();
  p.denied(fresh); p.denied(old);
  auto healthy = p.bind(1); p.allowed(healthy,true);
  REQUIRE(p.s.tree.revoke_capability(p.s.target,C::message_receive));
  p.denied(healthy);
}
TEST_CASE("Pool messaging rejects malformed envelope and foreign tag", "[message][process][generation]") {
  PoolSessions p;
  ProcessPool pool{{spec("echo")}};
  REQUIRE(pool.start());
  ProcessPoolMessageAdmission a(p.s.tree,pool,0,{p.s.a,p.s.aw},1,p.s.routes);
  int calls = 0;
  for (const auto& bytes : {envelope(2,1,0),envelope(1,2,0),envelope(1,1,1)}) {
    REQUIRE_FALSE(a.request_and_deliver(p.s.target,"topic",bytes,
        [&](const MessageIdentity&,const Message&) { ++calls; }));
  }
  REQUIRE(calls == 0);
  REQUIRE(a.request_and_deliver(p.s.target,"topic",envelope(1,1,0),
      [&](const MessageIdentity&,const Message&) { ++calls; }));
  REQUIRE(calls == 1);
  REQUIRE_FALSE(a.request_and_deliver(p.s.target,"topic",request,{}));
}
TEST_CASE("Pool messaging shutdown drains active callback before returning", "[message][process][generation]") {
  PoolSessions p;
  REQUIRE(p.pool.start()); auto adapter = p.bind();
  std::promise<void> entered, release, shutdown_entered;
  auto ready = entered.get_future();
  auto gate = release.get_future();
  auto shutdown_ready = shutdown_entered.get_future();
  auto delivery = std::async(std::launch::async,[&] {
    return adapter.request_and_deliver(p.s.target,"topic",request,
        [&](const MessageIdentity&,const Message&) { entered.set_value(); gate.wait(); });
  });
  const bool callback_entered = ready.wait_for(3s) == std::future_status::ready;
  if (!callback_entered) { release.set_value(); (void)delivery.get(); FAIL("callback not entered"); }
  auto stopping = std::async(std::launch::async,[&] {
    shutdown_entered.set_value(); return p.pool.shutdown();
  });
  shutdown_ready.wait();
  const bool completed_while_callback_active = stopping.wait_for(300ms) == std::future_status::ready;
  release.set_value();
  const bool delivered = delivery.get();
  const auto stopped = stopping.get();
  REQUIRE(delivered); REQUIRE(stopped);
  REQUIRE_FALSE(completed_while_callback_active);
  p.denied(adapter);
}
TEST_CASE("Pool messaging refuses same-pool shutdown from callback without mutation", "[message][process][generation]") {
  PoolSessions p;
  REQUIRE(p.pool.start()); auto adapter = p.bind();
  Workers::process::Status stopped;
  REQUIRE(adapter.request_and_deliver(p.s.target,"topic",request,
      [&](const MessageIdentity&,const Message&) { stopped = p.pool.shutdown(); }));
  REQUIRE(stopped.code == ErrorCode::invalid_configuration);
  p.allowed(adapter);
}
TEST_CASE("Pool messaging refuses same-pool supervision from callback without mutation", "[message][process][generation]") {
  PoolSessions p;
  REQUIRE(p.pool.start()); auto adapter = p.bind();
  Workers::process::Status tick;
  REQUIRE(adapter.request_and_deliver(p.s.target,"topic",request,
      [&](const MessageIdentity&,const Message&) { tick = p.pool.supervise_once(); }));
  REQUIRE(tick.code == ErrorCode::invalid_configuration);
  p.allowed(adapter);
}
TEST_CASE("Pool messaging permits nested delivery and releases barrier on exception", "[message][process][generation]") {
  PoolSessions p;
  REQUIRE(p.pool.start()); auto adapter = p.bind(); auto other = p.bind(1);
  bool caught = false;
  try {
    (void)adapter.request_and_deliver(p.s.target,"topic",request,
        [&](const MessageIdentity&,const Message&) {
          p.allowed(other,true);
          REQUIRE(p.pool.slot_handle(0).has_value());
          throw std::runtime_error("pool callback");
        });
  } catch (const std::runtime_error& e) { caught = std::string(e.what()) == "pool callback"; }
  REQUIRE(caught);
  p.allowed(adapter);
  REQUIRE(p.pool.shutdown()); p.denied(adapter);
}
TEST_CASE("Pool messaging stale binding cannot send IPC to the replacement child", "[message][process][generation]") {
  PoolSessions p;
  REQUIRE(p.pool.start()); auto old = p.bind();
  REQUIRE(p.pool.shutdown()); REQUIRE(p.pool.start());
  auto current = p.pool.slot_handle(0).value();
  constexpr std::array command{std::byte{0xcc}};
  int calls = 0;
  REQUIRE_FALSE(old.request_and_deliver(p.s.target,"crash",command,
      [&](const MessageIdentity&,const Message&) { ++calls; }));
  REQUIRE(calls == 0);
  REQUIRE_FALSE(p.pool.unexpected_exit(current).has_value());
  auto fresh = p.bind(); p.allowed(fresh);
}
TEST_CASE("Pool messaging concurrent supervision cannot replace during active callback", "[message][process][generation]") {
  PoolSessions p;
  REQUIRE(p.pool.start()); auto adapter = p.bind();
  const auto handle = p.pool.slot_handle(0).value();
  std::promise<bool> entered;
  std::promise<void> release, tick_entered;
  auto ready = entered.get_future();
  auto gate = release.get_future();
  auto tick_ready = tick_entered.get_future();
  auto delivery = std::async(std::launch::async,[&] {
    return adapter.request_and_deliver(p.s.target,"topic",request,
        [&](const MessageIdentity&,const Message&) {
          // Nested request kills the real child. The outer callback remains
          // active and must retain the invalidation barrier after nesting.
          constexpr std::array command{std::byte{0xcc}};
          int calls = 0;
          const bool accepted = adapter.request_and_deliver(p.s.target,"crash",command,
              [&](const MessageIdentity&,const Message&) { ++calls; });
          const auto exit = p.pool.unexpected_exit(handle);
          entered.set_value(!accepted && calls == 0 && exit && exit->signal == SIGKILL);
          gate.wait();
        });
  });
  const bool callback_entered = ready.wait_for(3s) == std::future_status::ready;
  if (!callback_entered) { release.set_value(); (void)delivery.get(); FAIL("callback not entered"); }
  const bool crashed = ready.get();
  auto tick = std::async(std::launch::async,[&] {
    tick_entered.set_value(); return p.pool.supervise_once();
  });
  tick_ready.wait();
  const bool completed_while_callback_active = tick.wait_for(300ms) == std::future_status::ready;
  release.set_value();
  const bool delivered = delivery.get();
  const auto supervised = tick.get();
  REQUIRE(crashed); REQUIRE(delivered); REQUIRE(supervised);
  REQUIRE_FALSE(completed_while_callback_active);
  REQUIRE_FALSE(p.pool.is_current(handle));
  auto fresh = p.bind(); p.allowed(fresh); p.denied(adapter);
}
TEST_CASE("Pool messaging new slot binding does not revive torn down logical identity", "[message][process][generation]") {
  PoolSessions p;
  REQUIRE(p.pool.start()); auto old = p.bind(); p.allowed(old);
  REQUIRE(p.s.tree.stop_subtree(p.s.a));
  auto new_domain = p.s.tree.create_child(p.s.tree.root()).value();
  auto new_worker = p.s.tree.attach_worker(new_domain).value();
  REQUIRE_FALSE(new_domain == p.s.a);
  REQUIRE_FALSE(new_worker == p.s.aw);
  REQUIRE(p.pool.shutdown()); REQUIRE(p.pool.start());
  auto stale_logical = p.bind(); p.denied(stale_logical);
  ProcessPoolMessageAdmission fresh(p.s.tree,p.pool,0,{new_domain,new_worker},1,{{new_domain,p.s.target}});
  int calls = 0;
  REQUIRE(fresh.request_and_deliver(p.s.target,"topic",request,
      [&](const MessageIdentity& sender,const Message&) {
        ++calls; REQUIRE(sender.domain == new_domain); REQUIRE(sender.worker == new_worker);
      }));
  REQUIRE(calls == 1);
}

namespace {
// Hold only the existing tree dispatch gate. The child answers and exits while
// the pool adapter waits for that gate. Observe exit via the pool mutex, which
// also ensures the request no longer pins the ProcessWorker. A replacement
// can then occur before the response is eligible for logical dispatch.
void expect_pending_response_denied(bool replace) {
  PoolSessions p;
  REQUIRE(p.pool.start()); auto adapter = p.bind();
  const auto handle = p.pool.slot_handle(0).value();
  MessageAdmission local(p.s.tree);
  std::future<bool> pending;
  int calls = 0;
  std::optional<Workers::process::ProcessExit> observed;
  Workers::process::Status tick;
  const Message hold{"hold",{}};
  const bool held = local.deliver(p.s.a,p.s.aw,p.s.a,hold,[&](const Message&) {
    pending = std::async(std::launch::async,[&] {
      constexpr std::array command{std::byte{0xcd}};
      return adapter.request_and_deliver(p.s.target,"response-before-exit",command,
          [&](const MessageIdentity&,const Message&) { ++calls; });
    });
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    while (std::chrono::steady_clock::now() < deadline) {
      observed = p.pool.unexpected_exit(handle);
      if (observed) break;
      std::this_thread::yield();
    }
    if (observed && replace) tick = p.pool.supervise_once();
  });
  // Join only after releasing the tree gate, even on a failed setup.
  const bool delivered = pending.valid() && pending.get();
  REQUIRE(held); REQUIRE(observed.has_value());
  REQUIRE(observed->exit_code == 23);
  if (replace) {
    REQUIRE(tick); REQUIRE_FALSE(p.pool.is_current(handle));
    auto fresh = p.bind(); p.allowed(fresh);
  }
  REQUIRE(calls == 0);
  REQUIRE_FALSE(delivered);
}
}
TEST_CASE("Pool messaging refuses a pending reply after its child death is observed", "[message][process][generation]") {
  expect_pending_response_denied(false);
}
TEST_CASE("Pool messaging refuses a pending reply after its child is replaced", "[message][process][generation]") {
  expect_pending_response_denied(true);
}

// v0.9 Slice 04: invalidated logical authority must not initiate IPC.
// A real crash-on-command child makes an unauthorized IPC observable even
// when the adapter ultimately returns false and never calls the callback.
namespace {
enum class InvalidBinding { stopped_sender, revoked_send, stopped_target, revoked_receive, wrong_worker, missing_route };
struct InvalidatedSession {
  Sessions s;
  MessageIdentity sender{s.a,s.aw};
  std::vector<MessageRoute> routes{s.routes};
  DomainHandle healthy_target{s.target};
  explicit InvalidatedSession(InvalidBinding reason) {
    switch (reason) {
      case InvalidBinding::stopped_sender: {
        REQUIRE(s.tree.stop_subtree(s.a));
        const auto replacement = s.tree.create_child(s.tree.root()).value();
        REQUIRE(replacement != s.a);
        REQUIRE(s.tree.attach_worker(replacement).value() != s.aw);
        break;
      }
      case InvalidBinding::revoked_send: REQUIRE(s.tree.revoke_capability(s.a,C::message_send)); break;
      case InvalidBinding::stopped_target:
        REQUIRE(s.tree.stop_subtree(s.target));
        healthy_target = s.tree.create_child(s.tree.root()).value();
        REQUIRE(healthy_target != s.target);
        break;
      case InvalidBinding::revoked_receive:
        REQUIRE(s.tree.revoke_capability(s.target,C::message_receive));
        healthy_target = s.tree.create_child(s.tree.root()).value();
        break;
      case InvalidBinding::wrong_worker: sender.worker = s.bw; break;
      case InvalidBinding::missing_route: routes.clear(); break;
    }
  }
  template<class Adapter> void reject_without_callback(Adapter& adapter) {
    constexpr std::array command{std::byte{0xcc}};
    int calls = 0;
    REQUIRE_FALSE(adapter.request_and_deliver(s.target,"invalidated",command,
        [&](const MessageIdentity&,const Message&) { ++calls; }));
    REQUIRE(calls == 0);
  }
  template<class Adapter> void healthy(Adapter& adapter) {
    int calls = 0;
    REQUIRE(adapter.request_and_deliver(healthy_target,"healthy",request,
        [&](const MessageIdentity& sender,const Message& msg) {
          ++calls;
          REQUIRE(sender.domain == s.b);
          REQUIRE(sender.worker == s.bw);
          REQUIRE(msg.body == expected_body);
        }));
    REQUIRE(calls == 1);
  }
};
void expect_direct_preflight(InvalidBinding reason) {
  InvalidatedSession f(reason);
  ProcessWorker child(spec("message-identity-a-crash-on-command")), sibling(spec("message-identity-b"));
  REQUIRE(child.start()); REQUIRE(sibling.start());
  ProcessMessageAdmission denied(f.s.tree,child,f.sender,1,f.routes);
  f.reject_without_callback(denied);
  ProcessMessageAdmission healthy(f.s.tree,sibling,{f.s.b,f.s.bw},2,{{f.s.b,f.healthy_target}});
  f.healthy(healthy);
  REQUIRE(child.state() == Workers::process::State::running);
  ProcessMessageAdmission rebound(f.s.tree,child,{f.s.b,f.s.bw},1,{{f.s.b,f.healthy_target}});
  f.healthy(rebound);
}
void expect_pool_preflight(InvalidBinding reason) {
  InvalidatedSession f(reason);
  ProcessPool pool{{spec("message-identity-a-crash-on-command"),spec("message-identity-b")}};
  REQUIRE(pool.start());
  const auto original = pool.slot_handle(0).value();
  const auto sibling = pool.slot_handle(1).value();
  ProcessPoolMessageAdmission denied(f.s.tree,pool,0,f.sender,1,f.routes);
  f.reject_without_callback(denied);
  ProcessPoolMessageAdmission healthy(f.s.tree,pool,1,{f.s.b,f.s.bw},2,{{f.s.b,f.healthy_target}});
  f.healthy(healthy);
  REQUIRE_FALSE(pool.unexpected_exit(original).has_value());
  REQUIRE(pool.is_current(original)); REQUIRE(pool.is_current(sibling));
  ProcessPoolMessageAdmission rebound(f.s.tree,pool,0,{f.s.b,f.s.bw},1,{{f.s.b,f.healthy_target}});
  f.healthy(rebound);
}
}
TEST_CASE("Process preflight prevents IPC from a stopped sender after handle reuse", "[message][process][lifecycle]") { expect_direct_preflight(InvalidBinding::stopped_sender); }
TEST_CASE("Process preflight prevents IPC from a revoked sender", "[message][process][lifecycle]") { expect_direct_preflight(InvalidBinding::revoked_send); }
TEST_CASE("Process preflight prevents IPC to a stopped target after handle reuse", "[message][process][lifecycle]") { expect_direct_preflight(InvalidBinding::stopped_target); }
TEST_CASE("Process preflight prevents IPC to a revoked receiver", "[message][process][lifecycle]") { expect_direct_preflight(InvalidBinding::revoked_receive); }
TEST_CASE("Process preflight prevents IPC with mismatched worker ownership", "[message][process][lifecycle]") { expect_direct_preflight(InvalidBinding::wrong_worker); }
TEST_CASE("Process preflight prevents IPC without a directed route", "[message][process][lifecycle]") { expect_direct_preflight(InvalidBinding::missing_route); }
TEST_CASE("Pool preflight prevents IPC from a stopped sender after handle reuse", "[message][process][lifecycle]") { expect_pool_preflight(InvalidBinding::stopped_sender); }
TEST_CASE("Pool preflight prevents IPC from a revoked sender", "[message][process][lifecycle]") { expect_pool_preflight(InvalidBinding::revoked_send); }
TEST_CASE("Pool preflight prevents IPC to a stopped target after handle reuse", "[message][process][lifecycle]") { expect_pool_preflight(InvalidBinding::stopped_target); }
TEST_CASE("Pool preflight prevents IPC to a revoked receiver", "[message][process][lifecycle]") { expect_pool_preflight(InvalidBinding::revoked_receive); }
TEST_CASE("Pool preflight prevents IPC with mismatched worker ownership", "[message][process][lifecycle]") { expect_pool_preflight(InvalidBinding::wrong_worker); }
TEST_CASE("Pool preflight prevents IPC without a directed route", "[message][process][lifecycle]") { expect_pool_preflight(InvalidBinding::missing_route); }

TEST_CASE("Process pending successful reply cannot dispatch after observed shutdown", "[message][process][lifecycle]") {
  Sessions s;
  auto options = spec("two-in-flight-reversed");
  options.request_timeout = 4s;
  ProcessWorker child(options);
  REQUIRE(child.start());
  ProcessMessageAdmission adapter(s.tree,child,{s.a,s.aw},1,s.routes);
  MessageAdmission local(s.tree);
  std::future<bool> pending;
  Workers::process::Response barrier1, barrier2;
  Workers::process::Status stopped;
  int calls = 0;
  const bool held = local.deliver(s.a,s.aw,s.a,Message{"hold",{}},[&](const Message&) {
    pending = std::async(std::launch::async,[&] {
      return adapter.request_and_deliver(s.target,"pending",envelope(1,1,1,{std::byte{42}}),
          [&](const MessageIdentity&,const Message&) { ++calls; });
    });
    // The existing fixture writes both replies before reading a third request.
    // Its third reply proves the single receiver processed the adapter reply
    // before shutdown, independent of initial request ordering.
    barrier1 = child.request(request);
    if (barrier1.status) barrier2 = child.request(request);
    stopped = child.shutdown();
  });
  // No assertion or join inside the tree-gate callback.
  const bool delivered = pending.valid() && pending.get();
  REQUIRE(held); REQUIRE(barrier1.status); REQUIRE(barrier2.status);
  REQUIRE(stopped); REQUIRE(child.state() != Workers::process::State::running);
  REQUIRE(calls == 0); REQUIRE_FALSE(delivered);
}

TEST_CASE("Process and pool FIFO snapshots recheck subtree invalidation and preserve siblings", "[message][process][lifecycle][queue]") {
  PoolSessions p;
  REQUIRE(p.pool.start());
  ProcessWorker child(spec("message-identity-a"));
  REQUIRE(child.start());
  ProcessMessageAdmission direct(p.s.tree,child,{p.s.a,p.s.aw},1,p.s.routes);
  auto first = p.bind(); auto sibling = p.bind(1);
  MessageAdmissionQueue queue(p.s.tree,p.s.routes);
  auto enqueue = [&](const MessageIdentity& sender,const Message& msg) {
    REQUIRE(queue.enqueue(sender.domain,sender.worker,p.s.target,msg));
  };
  REQUIRE(direct.request_and_deliver(p.s.target,"direct",request,enqueue));
  REQUIRE(first.request_and_deliver(p.s.target,"pool",request,enqueue));
  REQUIRE(sibling.request_and_deliver(p.s.target,"sibling",request,enqueue));
  REQUIRE(p.s.tree.stop_subtree(p.s.a));
  const auto replacement = p.s.tree.create_child(p.s.tree.root()).value();
  REQUIRE(replacement != p.s.a);
  REQUIRE(p.s.tree.attach_worker(replacement).value() != p.s.aw);
  int calls = 0;
  auto dispatch = [&](const QueuedMessageMetadata& meta,const Message& msg) {
    ++calls; REQUIRE(meta.sender.domain == p.s.b); REQUIRE(meta.sender.worker == p.s.bw);
    REQUIRE(msg.topic == "sibling"); REQUIRE(msg.body == expected_body);
  };
  using QR = QueueDispatchResult;
  REQUIRE(queue.try_dispatch(dispatch) == QR::rejected);
  REQUIRE(queue.try_dispatch(dispatch) == QR::rejected);
  REQUIRE(calls == 0);
  REQUIRE(queue.try_dispatch(dispatch) == QR::delivered);
  REQUIRE(calls == 1); REQUIRE(queue.try_dispatch(dispatch) == QR::empty);
  p.allowed(sibling,true);
}

// v0.9 Slice 05: shutdown must drain already admitted callbacks. The
// asynchronous callbacks have bounded fallback waits; join before assertions.
namespace {
using Workers::process::Status;
void direct_shutdown_drains(bool exceptional) {
  Sessions s;
  ProcessWorker child(spec("message-identity-a"));
  REQUIRE(child.start());
  ProcessMessageAdmission adapter(s.tree,child,{s.a,s.aw},1,s.routes);
  std::promise<void> entered, release, shutdown_entered;
  auto ready = entered.get_future();
  auto gate = release.get_future();
  auto shutdown_ready = shutdown_entered.get_future();
  bool released = false;
  auto delivery = std::async(std::launch::async,[&] {
    try {
      return adapter.request_and_deliver(s.target,"drain",request,
          [&](const MessageIdentity&,const Message&) {
            entered.set_value();
            released = gate.wait_for(4s) == std::future_status::ready;
            if (exceptional) throw std::runtime_error("shutdown unwind");
          });
    } catch (const std::runtime_error& e) {
      return exceptional && std::string(e.what()) == "shutdown unwind";
    }
  });
  const bool callback_entered = ready.wait_for(3s) == std::future_status::ready;
  if (!callback_entered) { release.set_value(); (void)delivery.get(); FAIL("callback not entered"); }
  auto stopping = std::async(std::launch::async,[&] {
    shutdown_entered.set_value(); return child.shutdown();
  });
  const bool stop_entered = shutdown_ready.wait_for(3s) == std::future_status::ready;
  const bool stopped_early = stopping.wait_for(300ms) == std::future_status::ready;
  release.set_value();
  const bool delivered_or_unwound = delivery.get();
  const auto stopped = stopping.get();
  REQUIRE(stop_entered); REQUIRE(released); REQUIRE(delivered_or_unwound); REQUIRE(stopped);
  REQUIRE(child.state() != Workers::process::State::running);
  expect_denied(adapter,s.target);
  REQUIRE_FALSE(stopped_early);
}
struct ManagedPool {
  Sessions s;
  Supervisor logical;
  WorkerHandle logical_worker = logical.attach_worker(logical.root()).value();
  ProcessPool pool{{spec("message-identity-a")}};
  ProcessPoolAdmission admission{s.tree,s.a,s.aw,pool};
  ProcessPoolSupervisor monitor{logical,logical_worker,pool,10ms};
  ProcessPoolDomainLifecycle lifecycle{s.tree,s.a,admission,monitor,pool};
  ProcessPoolMessageAdmission bind() { return {s.tree,pool,0,{s.a,s.aw},1,s.routes}; }
  void allowed(ProcessPoolMessageAdmission& adapter) {
    int calls = 0;
    REQUIRE(adapter.request_and_deliver(s.target,"live",request,
        [&](const MessageIdentity&,const Message& msg) { ++calls; REQUIRE(msg.body == expected_body); }));
    REQUIRE(calls == 1);
  }
};
}
TEST_CASE("Direct process refuses same-session shutdown from its delivery callback", "[message][process][shutdown]") {
  Sessions s;
  ProcessWorker child(spec("message-identity-a"));
  REQUIRE(child.start());
  ProcessMessageAdmission adapter(s.tree,child,{s.a,s.aw},1,s.routes);
  Status stopped;
  REQUIRE(adapter.request_and_deliver(s.target,"shutdown",request,
      [&](const MessageIdentity&,const Message&) { stopped = child.shutdown(); }));
  REQUIRE(stopped.code == ErrorCode::invalid_configuration);
  REQUIRE(child.state() == Workers::process::State::running);
  REQUIRE(adapter.request_and_deliver(s.target,"still live",request,
      [](const MessageIdentity&,const Message&) {}));
  REQUIRE(child.shutdown());
}
TEST_CASE("Direct process external shutdown drains its active callback", "[message][process][shutdown]") {
  direct_shutdown_drains(false);
}
TEST_CASE("Direct process external shutdown drains exceptional callback unwind", "[message][process][shutdown]") {
  direct_shutdown_drains(true);
}
TEST_CASE("Direct process callback may stop an unrelated idle session", "[message][process][shutdown]") {
  Sessions s;
  ProcessWorker child(spec("message-identity-a")), other(spec("message-identity-b"));
  REQUIRE(child.start()); REQUIRE(other.start());
  ProcessMessageAdmission adapter(s.tree,child,{s.a,s.aw},1,s.routes);
  Status stopped;
  REQUIRE(adapter.request_and_deliver(s.target,"other",request,
      [&](const MessageIdentity&,const Message&) { stopped = other.shutdown(); }));
  REQUIRE(stopped);
  REQUIRE(other.state() != Workers::process::State::running);
  REQUIRE(child.state() == Workers::process::State::running);
  REQUIRE(child.shutdown());
}
TEST_CASE("Managed pool rejects subtree shutdown from local callback before retiring child", "[message][process][shutdown]") {
  ManagedPool p;
  REQUIRE(p.lifecycle.start());
  auto adapter = p.bind();
  const auto original = p.pool.slot_handle(0).value();
  MessageAdmission local(p.s.tree);
  Status stopped;
  REQUIRE(local.deliver(p.s.b,p.s.bw,p.s.b,Message{"local",{}},
      [&](const Message&) { stopped = p.lifecycle.stop_subtree(); }));
  REQUIRE(stopped.code == ErrorCode::invalid_configuration);
  REQUIRE(p.s.tree.is_live(p.s.a));
  REQUIRE(p.pool.is_current(original));
  p.allowed(adapter);
  REQUIRE(p.pool.shutdown()); REQUIRE(p.lifecycle.start());
  REQUIRE(p.lifecycle.stop_subtree());
  REQUIRE_FALSE(p.s.tree.is_live(p.s.a));
  REQUIRE(p.s.tree.is_live(p.s.b));
}
TEST_CASE("Managed pool rejects subtree shutdown from pool callback before revoking admission", "[message][process][shutdown]") {
  ManagedPool p;
  REQUIRE(p.lifecycle.start());
  auto adapter = p.bind();
  const auto original = p.pool.slot_handle(0).value();
  Status stopped;
  REQUIRE(adapter.request_and_deliver(p.s.target,"shutdown",request,
      [&](const MessageIdentity&,const Message&) { stopped = p.lifecycle.stop_subtree(); }));
  REQUIRE(stopped.code == ErrorCode::invalid_configuration);
  REQUIRE(p.s.tree.is_live(p.s.a));
  REQUIRE(p.pool.is_current(original));
  p.allowed(adapter);
  REQUIRE(p.pool.shutdown());
  REQUIRE(p.lifecycle.start());
  REQUIRE(p.lifecycle.stop_subtree());
  REQUIRE_FALSE(p.lifecycle.start());
}
TEST_CASE("Managed pool external subtree shutdown waits for active tree callback before retirement", "[message][process][shutdown]") {
  ManagedPool p;
  REQUIRE(p.lifecycle.start());
  auto adapter = p.bind();
  const auto original = p.pool.slot_handle(0).value();
  MessageAdmission local(p.s.tree);
  std::promise<void> entered, release, shutdown_entered;
  auto ready = entered.get_future();
  auto gate = release.get_future();
  auto shutdown_ready = shutdown_entered.get_future();
  bool released = false;
  auto delivery = std::async(std::launch::async,[&] {
    return local.deliver(p.s.b,p.s.bw,p.s.b,Message{"hold",{}},
        [&](const Message&) {
          entered.set_value(); released = gate.wait_for(4s) == std::future_status::ready;
        });
  });
  const bool callback_entered = ready.wait_for(3s) == std::future_status::ready;
  if (!callback_entered) { release.set_value(); (void)delivery.get(); FAIL("callback not entered"); }
  auto stopping = std::async(std::launch::async,[&] {
    shutdown_entered.set_value(); return p.lifecycle.stop_subtree();
  });
  const bool stop_entered = shutdown_ready.wait_for(3s) == std::future_status::ready;
  const bool stopped_early = stopping.wait_for(300ms) == std::future_status::ready;
  const bool slot_retained = p.pool.is_current(original);
  release.set_value();
  const bool delivered = delivery.get();
  const auto stopped = stopping.get();
  REQUIRE(stop_entered); REQUIRE(released); REQUIRE(delivered); REQUIRE(stopped);
  REQUIRE_FALSE(stopped_early);
  REQUIRE_FALSE(p.s.tree.is_live(p.s.a)); REQUIRE(p.s.tree.is_live(p.s.b));
  REQUIRE_FALSE(p.pool.slot_handle(0).has_value());
  REQUIRE_FALSE(p.lifecycle.start());
  REQUIRE_FALSE(adapter.request_and_deliver(p.s.target,"stale",request,
      [](const MessageIdentity&,const Message&) {}));
  REQUIRE(slot_retained);
}
TEST_CASE("Managed pool can shut down after delivery exception without resurrection", "[message][process][shutdown]") {
  ManagedPool p;
  REQUIRE(p.lifecycle.start());
  auto adapter = p.bind();
  bool caught = false;
  try {
    (void)adapter.request_and_deliver(p.s.target,"exception",request,
        [](const MessageIdentity&,const Message&) { throw std::runtime_error("managed unwind"); });
  } catch (const std::runtime_error& e) { caught = std::string(e.what()) == "managed unwind"; }
  REQUIRE(caught);
  p.allowed(adapter);
  REQUIRE(p.lifecycle.stop_subtree());
  REQUIRE_FALSE(p.pool.slot_handle(0).has_value());
  REQUIRE_FALSE(p.lifecycle.start());
  REQUIRE(p.s.tree.is_live(p.s.b));
}

// v0.9 Slice 07: forwarding is performed by the bound adapter, not by
// a callback re-supplying authenticated identities to the FIFO.
TEST_CASE("Integrated local thread direct process and pool share one policy FIFO", "[message][process][routing]") {
  PoolSessions p;
  REQUIRE(p.pool.start());
  ProcessWorker child(spec("message-identity-a"));
  REQUIRE(child.start());
  ProcessMessageAdmission direct(p.s.tree,child,{p.s.a,p.s.aw},1,p.s.routes);
  auto second = p.bind(1);
  MessageAdmissionQueue queue(p.s.tree,p.s.routes);
  auto local = std::async(std::launch::async,[&] {
    return queue.enqueue(p.s.b,p.s.bw,p.s.target,{"thread",{9}});
  });
  REQUIRE(local.get());
  REQUIRE(direct.request_and_enqueue(p.s.target,std::string("p\0x",3),request,queue));
  REQUIRE(second.request_and_enqueue(p.s.target,"pool",request,queue));
  using QR = QueueDispatchResult;
  const auto check = [&](MessageIdentity expected,const Message& expected_message) {
    int calls = 0;
    REQUIRE(queue.try_dispatch([&](const QueuedMessageMetadata& meta,const Message& msg) {
      ++calls;
      REQUIRE(meta.sender.domain == expected.domain);
      REQUIRE(meta.sender.worker == expected.worker);
      REQUIRE(meta.target == p.s.target);
      REQUIRE_FALSE(meta.broker.has_value());
      REQUIRE(msg.topic == expected_message.topic);
      REQUIRE(msg.body == expected_message.body);
    }) == QR::delivered);
    REQUIRE(calls == 1);
  };
  check({p.s.b,p.s.bw},{"thread",{9}});
  check({p.s.a,p.s.aw},{std::string("p\0x",3),expected_body});
  check({p.s.b,p.s.bw},{"pool",expected_body});
  REQUIRE(queue.try_dispatch([](const QueuedMessageMetadata&,const Message&) {}) == QR::empty);
}
TEST_CASE("Direct process forwarding refuses a queue without route before IPC", "[message][process][routing]") {
  Sessions s;
  ProcessWorker child(spec("message-identity-a-crash-on-command"));
  REQUIRE(child.start());
  ProcessMessageAdmission adapter(s.tree,child,{s.a,s.aw},1,s.routes);
  MessageAdmissionQueue denied(s.tree);
  constexpr std::array command{std::byte{0xcc}};
  REQUIRE_FALSE(adapter.request_and_enqueue(s.target,"deny",command,denied));
  REQUIRE(child.state() == Workers::process::State::running);
  REQUIRE(denied.try_dispatch([](const QueuedMessageMetadata&,const Message&) {}) == QueueDispatchResult::empty);
  int calls = 0;
  REQUIRE(adapter.request_and_deliver(s.target,"healthy",request,[&](const MessageIdentity&,const Message&) { ++calls; }));
  REQUIRE(calls == 1);
}
TEST_CASE("Pool forwarding refuses a queue without route before IPC", "[message][process][routing]") {
  PoolSessions p;
  REQUIRE(p.pool.start());
  auto adapter = p.bind();
  const auto slot = p.pool.slot_handle(0).value();
  MessageAdmissionQueue denied(p.s.tree);
  constexpr std::array command{std::byte{0xcc}};
  REQUIRE_FALSE(adapter.request_and_enqueue(p.s.target,"deny",command,denied));
  REQUIRE_FALSE(p.pool.unexpected_exit(slot).has_value());
  REQUIRE(p.pool.is_current(slot));
  REQUIRE(denied.try_dispatch([](const QueuedMessageMetadata&,const Message&) {}) == QueueDispatchResult::empty);
  p.allowed(adapter);
}
TEST_CASE("Process and pool forwarding refuse a foreign FIFO before IPC", "[message][process][routing]") {
  PoolSessions p;
  REQUIRE(p.pool.start());
  ProcessWorker child(spec("message-identity-a-crash-on-command"));
  REQUIRE(child.start());
  ProcessMessageAdmission direct(p.s.tree,child,{p.s.a,p.s.aw},1,p.s.routes);
  auto pooled = p.bind();
  Sessions foreign;
  MessageAdmissionQueue queue(foreign.tree,foreign.routes);
  constexpr std::array command{std::byte{0xcc}};
  const auto slot = p.pool.slot_handle(0).value();
  REQUIRE_FALSE(direct.request_and_enqueue(p.s.target,"foreign",command,queue));
  REQUIRE_FALSE(pooled.request_and_enqueue(p.s.target,"foreign",command,queue));
  REQUIRE(child.state() == Workers::process::State::running);
  REQUIRE_FALSE(p.pool.unexpected_exit(slot).has_value());
  REQUIRE(p.pool.is_current(slot));
  REQUIRE(queue.try_dispatch([](const QueuedMessageMetadata&,const Message&) {}) == QueueDispatchResult::empty);
  p.allowed(pooled);
  int calls = 0;
  REQUIRE(direct.request_and_deliver(p.s.target,"healthy",request,[&](const MessageIdentity&,const Message&) { ++calls; }));
  REQUIRE(calls == 1);
}
TEST_CASE("Pool forwarding requires a fresh slot binding after restart", "[message][process][routing]") {
  PoolSessions p;
  REQUIRE(p.pool.start());
  auto old = p.bind();
  REQUIRE(p.pool.shutdown()); REQUIRE(p.pool.start());
  auto fresh = p.bind();
  MessageAdmissionQueue queue(p.s.tree,p.s.routes,{1,1,128});
  REQUIRE_FALSE(old.request_and_enqueue(p.s.target,"old",request,queue));
  REQUIRE(fresh.request_and_enqueue(p.s.target,"fresh",request,queue));
  REQUIRE_FALSE(fresh.request_and_enqueue(p.s.target,"full",request,queue));
  REQUIRE(queue.try_dispatch([&](const QueuedMessageMetadata& meta,const Message& msg) {
    REQUIRE(meta.sender.domain == p.s.a); REQUIRE(meta.sender.worker == p.s.aw);
    REQUIRE(meta.target == p.s.target); REQUIRE(msg.topic == "fresh");
    REQUIRE(msg.body == expected_body);
  }) == QueueDispatchResult::delivered);
  REQUIRE(fresh.request_and_enqueue(p.s.target,"next",request,queue));
}
TEST_CASE("Direct process forwarding retains logical identity for revocation recheck", "[message][process][routing]") {
  Sessions s;
  ProcessWorker child(spec("message-identity-a"));
  REQUIRE(child.start());
  ProcessMessageAdmission adapter(s.tree,child,{s.a,s.aw},1,s.routes);
  MessageAdmissionQueue queue(s.tree,s.routes,{1,1,128});
  REQUIRE(adapter.request_and_enqueue(s.target,"queued",request,queue));
  REQUIRE_FALSE(adapter.request_and_enqueue(s.target,"full",request,queue));
  REQUIRE(s.tree.revoke_capability(s.a,C::message_send));
  REQUIRE_FALSE(adapter.request_and_enqueue(s.target,"revoked",request,queue));
  int calls = 0;
  REQUIRE(queue.try_dispatch([&](const QueuedMessageMetadata&,const Message&) { ++calls; }) == QueueDispatchResult::rejected);
  REQUIRE(calls == 0);
  REQUIRE(queue.enqueue(s.b,s.bw,s.target,{"sibling",{7}}));
  REQUIRE(queue.try_dispatch([&](const QueuedMessageMetadata& meta,const Message&) {
    ++calls; REQUIRE(meta.sender.domain == s.b); REQUIRE(meta.sender.worker == s.bw);
  }) == QueueDispatchResult::delivered);
  REQUIRE(calls == 1);
}
TEST_CASE("Forwarding rejects malformed or wrong-tag process and pool responses", "[message][process][routing]") {
  Sessions s;
  ProcessWorker child(spec("message-identity-b"));
  ProcessPool pool{{spec("echo")}};
  REQUIRE(child.start()); REQUIRE(pool.start());
  ProcessMessageAdmission direct(s.tree,child,{s.a,s.aw},1,s.routes);
  ProcessPoolMessageAdmission pooled(s.tree,pool,0,{s.a,s.aw},1,s.routes);
  MessageAdmissionQueue queue(s.tree,s.routes);
  REQUIRE_FALSE(direct.request_and_enqueue(s.target,"wrong tag",request,queue));
  REQUIRE_FALSE(pooled.request_and_enqueue(s.target,"malformed",request,queue));
  REQUIRE(queue.try_dispatch([](const QueuedMessageMetadata&,const Message&) {}) == QueueDispatchResult::empty);
}
TEST_CASE("Forwarding cannot use permissive FIFO as substitute for missing adapter route", "[message][process][routing]") {
  PoolSessions p;
  REQUIRE(p.pool.start());
  ProcessWorker child(spec("message-identity-a-crash-on-command"));
  REQUIRE(child.start());
  ProcessMessageAdmission direct(p.s.tree,child,{p.s.a,p.s.aw},1);
  ProcessPoolMessageAdmission pooled(p.s.tree,p.pool,0,{p.s.a,p.s.aw},1);
  MessageAdmissionQueue queue(p.s.tree,p.s.routes);
  constexpr std::array command{std::byte{0xcc}};
  const auto slot = p.pool.slot_handle(0).value();
  REQUIRE_FALSE(direct.request_and_enqueue(p.s.target,"deny",command,queue));
  REQUIRE_FALSE(pooled.request_and_enqueue(p.s.target,"deny",command,queue));
  REQUIRE(child.state() == Workers::process::State::running);
  REQUIRE_FALSE(p.pool.unexpected_exit(slot).has_value());
  REQUIRE(p.pool.is_current(slot));
  REQUIRE(queue.try_dispatch([](const QueuedMessageMetadata&,const Message&) {}) == QueueDispatchResult::empty);
}
