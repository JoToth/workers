#include <catch2/catch_test_macros.hpp>
#include <Workers/runtime/multinode_message_admission.hpp>
#include <deque>
#include <atomic>
#include <chrono>
#include <future>
#include <type_traits>
#include <limits>
#include <stdexcept>
#include <utility>

namespace {
using namespace Workers::runtime;
using Workers::Queue::Message;
using C = Capability;
// Trusted verifier fixture, not a remote peer or actual cryptographic backend.
class SessionSource final : public MultinodeSessionSource {
 public:
  std::deque<MultinodeReceivedMessage> records;
  unsigned reads = 0;
  std::uint64_t next_sequence = 1;
  MessageIdentity sender;
  DomainHandle target;
  SessionSource(MessageIdentity sender, DomainHandle target, MultinodeReplayLimits limits = {})
      : MultinodeSessionSource(limits), sender(sender), target(target) {}
  std::optional<MultinodeReceivedMessage> receive() override {
    ++reads;
    if (records.empty()) return std::nullopt;
    auto result = std::move(records.front());
    records.pop_front();
    return result;
  }
  MultinodeReceivedMessage record(const MultinodeSessionIdentity& session,
                                  std::uint64_t sequence,
                                  Message message = {"topic", {0, 255, 7}}) {
    const MultinodeEnvelopeHeader header{1, sequence, sender, target};
    return {session, message, header, MultinodeVerifiedEnvelope{session, header, message}};
  }
  void push(std::optional<MultinodeSessionIdentity> session,
            Message message = {"topic", {0, 255, 7}}) {
    if (session) records.push_back(record(*session, next_sequence++, std::move(message)));
    else records.push_back({std::nullopt, std::move(message), std::nullopt, std::nullopt});
  }
};
struct PeerFixture {
  DomainTree tree;
  DomainHandle sender = tree.create_child(tree.root()).value();
  WorkerHandle worker = tree.attach_worker(sender).value();
  DomainHandle target = tree.create_child(tree.root()).value();
  SessionSource source{{sender, worker}, target};
  MultinodeSessionIdentity expected{"root-A", "peer-A", "session-1"};
  std::vector<MessageRoute> routes{{sender, target}};
  MultinodeMessageAdmission adapter{tree, source, expected, {sender, worker}, routes};
};
void refused(MultinodeMessageAdmission& adapter, DomainHandle target) {
  unsigned calls = 0;
  const bool delivered = adapter.try_dispatch(target, [&](const Message&) { ++calls; });
  REQUIRE(calls == 0);
  REQUIRE_FALSE(delivered);
}
void accepted(MultinodeMessageAdmission& adapter, DomainHandle target,
              const Message& expected = {"topic", {0, 255, 7}}) {
  unsigned calls = 0;
  REQUIRE(adapter.try_dispatch(target, [&](const Message& value) {
    ++calls;
    REQUIRE(value.topic == expected.topic);
    REQUIRE(value.body == expected.body);
  }));
  REQUIRE(calls == 1);
}
}

TEST_CASE("Multinode admission accepts a verified exact session and preserves bytes", "[message][multinode][auth]") {
  PeerFixture f;
  const Message binary{std::string("t\0x", 3), {0, 1, 255, 0}};
  f.source.push(f.expected, binary);
  accepted(f.adapter, f.target, binary);
  REQUIRE(f.source.reads == 1);
}
TEST_CASE("Multinode admission denies an unauthenticated record claiming a trusted identity", "[message][multinode][auth]") {
  PeerFixture f;
  f.source.push(std::nullopt, {"root-A/peer-A/session-1", {1, 2, 3}});
  refused(f.adapter, f.target);
  REQUIRE(f.source.reads == 1);
}
TEST_CASE("Multinode admission refuses a verified peer under a different trust root", "[message][multinode][auth]") {
  PeerFixture f;
  f.source.push(MultinodeSessionIdentity{"root-B", "peer-A", "session-1"});
  refused(f.adapter, f.target);
}
TEST_CASE("Multinode admission refuses another verified peer under the same trust root", "[message][multinode][auth]") {
  PeerFixture f;
  f.source.push(MultinodeSessionIdentity{"root-A", "peer-B", "session-1"});
  refused(f.adapter, f.target);
}
TEST_CASE("Multinode admission refuses a replacement session for the same verified peer", "[message][multinode][auth]") {
  PeerFixture f;
  f.source.push(MultinodeSessionIdentity{"root-A", "peer-A", "session-2"});
  refused(f.adapter, f.target);
  MultinodeMessageAdmission fresh(f.tree, f.source, {"root-A", "peer-A", "session-2"},
                                  {f.sender, f.worker}, f.routes);
  f.source.push(MultinodeSessionIdentity{"root-A", "peer-A", "session-2"});
  accepted(fresh, f.target);
}
TEST_CASE("Multinode admission refuses even a matching empty trust root", "[message][multinode][auth]") {
  PeerFixture f;
  const MultinodeSessionIdentity bad{"", "peer-A", "session-1"};
  MultinodeMessageAdmission adapter(f.tree, f.source, bad, {f.sender, f.worker}, f.routes);
  f.source.push(bad);
  refused(adapter, f.target);
}
TEST_CASE("Multinode admission refuses even a matching empty peer", "[message][multinode][auth]") {
  PeerFixture f;
  const MultinodeSessionIdentity bad{"root-A", "", "session-1"};
  MultinodeMessageAdmission adapter(f.tree, f.source, bad, {f.sender, f.worker}, f.routes);
  f.source.push(bad);
  refused(adapter, f.target);
}
TEST_CASE("Multinode admission refuses even a matching empty session", "[message][multinode][auth]") {
  PeerFixture f;
  const MultinodeSessionIdentity bad{"root-A", "peer-A", ""};
  MultinodeMessageAdmission adapter(f.tree, f.source, bad, {f.sender, f.worker}, f.routes);
  f.source.push(bad);
  refused(adapter, f.target);
}
TEST_CASE("Multinode admission snapshots the host identity and never rebinds from message data", "[message][multinode][auth]") {
  PeerFixture f;
  f.expected.peer = "peer-B";
  f.expected.session = "session-2";
  f.source.push(f.expected);
  refused(f.adapter, f.target);
  f.source.push(MultinodeSessionIdentity{"root-A", "peer-A", "session-1"});
  accepted(f.adapter, f.target);
}
TEST_CASE("Multinode admission denies a missing route or revoked logical sender despite authentication", "[message][multinode][auth]") {
  PeerFixture f;
  MultinodeMessageAdmission no_route(f.tree, f.source, f.expected, {f.sender, f.worker});
  f.source.push(f.expected);
  refused(no_route, f.target);
  REQUIRE(f.tree.revoke_capability(f.sender, C::message_send));
  f.source.push(f.expected);
  refused(f.adapter, f.target);
}
TEST_CASE("Multinode admission rejects a revoked receiver and stale sender despite authentication", "[message][multinode][auth]") {
  PeerFixture f;
  REQUIRE(f.tree.revoke_capability(f.target, C::message_receive));
  f.source.push(f.expected);
  refused(f.adapter, f.target);
  const auto independent_target = f.tree.create_child(f.tree.root()).value();
  MultinodeMessageAdmission stale(f.tree, f.source, f.expected, {f.sender, f.worker},
                                  {{f.sender, independent_target}});
  REQUIRE(f.tree.stop_subtree(f.sender));
  const auto replacement = f.tree.create_child(f.tree.root()).value();
  REQUIRE(f.tree.attach_worker(replacement).has_value());
  f.source.target = independent_target;
  f.source.push(f.expected);
  refused(stale, independent_target);
}
TEST_CASE("Multinode admission refuses a mismatched host logical worker binding", "[message][multinode][auth]") {
  PeerFixture f;
  const auto other = f.tree.create_child(f.tree.root()).value();
  const auto other_worker = f.tree.attach_worker(other).value();
  MultinodeMessageAdmission adapter(f.tree, f.source, f.expected, {f.sender, other_worker}, f.routes);
  f.source.sender.worker = other_worker; // Preserve independent ownership check.
  f.source.push(f.expected);
  refused(adapter, f.target);
}
TEST_CASE("Multinode admission consumes one rejected record then accepts a valid one", "[message][multinode][auth]") {
  PeerFixture f;
  f.source.push(std::nullopt);
  f.source.push(f.expected);
  refused(f.adapter, f.target);
  accepted(f.adapter, f.target);
  REQUIRE(f.source.reads == 2);
}
TEST_CASE("Multinode admission does not consume on empty callback and handles no record", "[message][multinode][auth]") {
  PeerFixture f;
  f.source.push(f.expected);
  REQUIRE_FALSE(f.adapter.try_dispatch(f.target, {}));
  REQUIRE(f.source.reads == 0);
  accepted(f.adapter, f.target);
  refused(f.adapter, f.target);
  REQUIRE(f.source.reads == 2);
}
TEST_CASE("Multinode admission preserves callback exceptions without retry", "[message][multinode][auth]") {
  PeerFixture f;
  f.source.push(f.expected);
  f.source.push(f.expected);
  unsigned calls = 0;
  bool threw = false;
  try {
    (void)f.adapter.try_dispatch(f.target, [&](const Message&) {
      ++calls;
      throw std::runtime_error("callback");
    });
  } catch (const std::runtime_error& e) {
    threw = std::string(e.what()) == "callback";
  }
  REQUIRE(threw);
  REQUIRE(calls == 1);
  REQUIRE(f.source.reads == 1);
  accepted(f.adapter, f.target);
}

TEST_CASE("Multinode envelope refuses missing decoded header", "[message][multinode][security]") {
  PeerFixture f;
  auto r = f.source.record(f.expected, 1, {std::string("t\0x", 3), {0, 255, 7}});
  r.envelope.reset();
  f.source.records.push_back(r);
  refused(f.adapter, f.target);
}

TEST_CASE("Multinode envelope refuses absent verification evidence", "[message][multinode][security]") {
  PeerFixture f;
  auto r = f.source.record(f.expected, 1, {std::string("t\0x", 3), {0, 255, 7}});
  r.verified_envelope.reset();
  f.source.records.push_back(r);
  refused(f.adapter, f.target);
}

TEST_CASE("Multinode envelope refuses modified binary topic", "[message][multinode][security]") {
  PeerFixture f;
  auto r = f.source.record(f.expected, 1, {std::string("t\0x", 3), {0, 255, 7}});
  r.message.topic[2] = 'y';
  f.source.records.push_back(r);
  refused(f.adapter, f.target);
}

TEST_CASE("Multinode envelope refuses modified binary body", "[message][multinode][security]") {
  PeerFixture f;
  auto r = f.source.record(f.expected, 1, {std::string("t\0x", 3), {0, 255, 7}});
  r.message.body[1] = 0;
  f.source.records.push_back(r);
  refused(f.adapter, f.target);
}

TEST_CASE("Multinode envelope refuses modified sequence", "[message][multinode][security]") {
  PeerFixture f;
  auto r = f.source.record(f.expected, 1, {std::string("t\0x", 3), {0, 255, 7}});
  r.envelope->sequence = std::numeric_limits<std::uint64_t>::max();
  f.source.records.push_back(r);
  refused(f.adapter, f.target);
}

TEST_CASE("Multinode envelope refuses modified version", "[message][multinode][security]") {
  PeerFixture f;
  auto r = f.source.record(f.expected, 1, {std::string("t\0x", 3), {0, 255, 7}});
  r.envelope->version = 2;
  f.source.records.push_back(r);
  refused(f.adapter, f.target);
}

TEST_CASE("Multinode envelope refuses unsupported verified version", "[message][multinode][security]") {
  PeerFixture f;
  auto r = f.source.record(f.expected, 1, {std::string("t\0x", 3), {0, 255, 7}});
  r.envelope->version = r.verified_envelope->header.version = 2;
  f.source.records.push_back(r);
  refused(f.adapter, f.target);
}

TEST_CASE("Multinode envelope refuses evidence from another session", "[message][multinode][security]") {
  PeerFixture f;
  auto r = f.source.record(f.expected, 1, {std::string("t\0x", 3), {0, 255, 7}});
  r.verified_envelope->session.session = "session-2";
  f.source.records.push_back(r);
  refused(f.adapter, f.target);
}

TEST_CASE("Multinode envelope refuses zero sequence", "[message][multinode][security]") {
  PeerFixture f;
  auto r = f.source.record(f.expected, 1, {std::string("t\0x", 3), {0, 255, 7}});
  r.envelope->sequence = r.verified_envelope->header.sequence = 0;
  f.source.records.push_back(r);
  refused(f.adapter, f.target);
}

TEST_CASE("Multinode envelope refuses other live sender", "[message][multinode][security]") {
  PeerFixture f;
  auto r = f.source.record(f.expected, 1, {std::string("t\0x", 3), {0, 255, 7}});
  const auto other = f.tree.create_child(f.tree.root()).value();
  r.envelope->sender = r.verified_envelope->header.sender = {other, f.tree.attach_worker(other).value()};
  f.source.records.push_back(r);
  refused(f.adapter, f.target);
}

TEST_CASE("Multinode envelope refuses other worker of bound domain", "[message][multinode][security]") {
  PeerFixture f;
  auto r = f.source.record(f.expected, 1, {std::string("t\0x", 3), {0, 255, 7}});
  r.envelope->sender.worker = r.verified_envelope->header.sender.worker = f.tree.attach_worker(f.sender).value();
  f.source.records.push_back(r);
  refused(f.adapter, f.target);
}

TEST_CASE("Multinode envelope refuses foreign sender", "[message][multinode][security]") {
  PeerFixture f;
  auto r = f.source.record(f.expected, 1, {std::string("t\0x", 3), {0, 255, 7}});
  DomainTree foreign;
  const auto other = foreign.create_child(foreign.root()).value();
  r.envelope->sender = r.verified_envelope->header.sender = {other, foreign.attach_worker(other).value()};
  f.source.records.push_back(r);
  refused(f.adapter, f.target);
}

TEST_CASE("Multinode envelope refuses modified sender matching host binding", "[message][multinode][security]") {
  PeerFixture f;
  auto r = f.source.record(f.expected, 1, {std::string("t\0x", 3), {0, 255, 7}});
  r.verified_envelope->header.sender.worker = f.tree.attach_worker(f.sender).value();
  f.source.records.push_back(r);
  refused(f.adapter, f.target);
}

TEST_CASE("Multinode envelope refuses modified target matching host binding", "[message][multinode][security]") {
  PeerFixture f;
  auto r = f.source.record(f.expected, 1, {std::string("t\0x", 3), {0, 255, 7}});
  r.verified_envelope->header.target = f.tree.create_child(f.tree.root()).value();
  f.source.records.push_back(r);
  refused(f.adapter, f.target);
}

TEST_CASE("Multinode envelope cannot redirect an authenticated message to a second permitted target", "[message][multinode][security]") {
  PeerFixture f;
  const auto other = f.tree.create_child(f.tree.root()).value();
  MultinodeMessageAdmission adapter(f.tree, f.source, f.expected, {f.sender, f.worker},
                                   {{f.sender, f.target}, {f.sender, other}});
  f.source.push(f.expected);
  refused(adapter, other);
}
TEST_CASE("Multinode replay accepts increasing sequences including gaps and identical data", "[message][multinode][security]") {
  PeerFixture f;
  for (const auto seq : {1u, 3u, 100u}) {
    f.source.records.push_back(f.source.record(f.expected, seq));
    accepted(f.adapter, f.target);
  }
}
TEST_CASE("Multinode replay refuses duplicate sequence even with different verified body", "[message][multinode][security]") {
  PeerFixture f;
  f.source.records.push_back(f.source.record(f.expected, 1));
  accepted(f.adapter, f.target);
  f.source.records.push_back(f.source.record(f.expected, 1, {"other", {4}}));
  refused(f.adapter, f.target);
}
TEST_CASE("Multinode replay refuses lower sequence and wraparound", "[message][multinode][security]") {
  PeerFixture f;
  f.source.records.push_back(f.source.record(f.expected, std::numeric_limits<std::uint64_t>::max()));
  accepted(f.adapter, f.target);
  f.source.records.push_back(f.source.record(f.expected, 1));
  refused(f.adapter, f.target);
}
TEST_CASE("Multinode replay state survives adapter replacement within a source session", "[message][multinode][security]") {
  PeerFixture f;
  const auto r = f.source.record(f.expected, 1);
  f.source.records.push_back(r);
  accepted(f.adapter, f.target);
  MultinodeMessageAdmission fresh(f.tree, f.source, f.expected, {f.sender, f.worker}, f.routes);
  f.source.records.push_back(r);
  refused(fresh, f.target);
}
TEST_CASE("Multinode replay consumes authenticated sequence even on logical policy denial", "[message][multinode][security]") {
  PeerFixture f;
  MultinodeMessageAdmission no_route(f.tree, f.source, f.expected, {f.sender, f.worker});
  const auto r = f.source.record(f.expected, 1);
  f.source.records.push_back(r);
  refused(no_route, f.target);
  f.source.records.push_back(r);
  refused(f.adapter, f.target);
}
TEST_CASE("Multinode replay consumes sequence before an exceptional callback", "[message][multinode][security]") {
  PeerFixture f;
  const auto r = f.source.record(f.expected, 1);
  f.source.records.push_back(r);
  bool threw = false;
  try {
    (void)f.adapter.try_dispatch(f.target, [](const Message&) { throw std::runtime_error("callback"); });
  } catch (const std::runtime_error& e) { threw = std::string(e.what()) == "callback"; }
  REQUIRE(threw);
  f.source.records.push_back(r);
  refused(f.adapter, f.target);
}
TEST_CASE("Multinode replay consumes sequence before nested callback dispatch", "[message][multinode][security]") {
  PeerFixture f;
  const auto r = f.source.record(f.expected, 1);
  f.source.records.push_back(r);
  f.source.records.push_back(r);
  REQUIRE(f.adapter.try_dispatch(f.target, [&](const Message&) { refused(f.adapter, f.target); }));
}
TEST_CASE("Multinode replay allows fresh authenticated session without resetting old session state", "[message][multinode][security]") {
  PeerFixture f;
  const auto r = f.source.record(f.expected, 1);
  f.source.records.push_back(r);
  accepted(f.adapter, f.target);
  const MultinodeSessionIdentity next{"root-A", "peer-A", "session-2"};
  MultinodeMessageAdmission fresh(f.tree, f.source, next, {f.sender, f.worker}, f.routes);
  f.source.records.push_back(f.source.record(next, 1));
  accepted(fresh, f.target);
  f.source.records.push_back(r);
  refused(f.adapter, f.target);
}
TEST_CASE("Multinode replay does not advance on invalid authentication or empty callback", "[message][multinode][security]") {
  PeerFixture f;
  auto invalid = f.source.record(f.expected, 100);
  invalid.authenticated_session.reset();
  f.source.records.push_back(invalid);
  refused(f.adapter, f.target);
  f.source.records.push_back(f.source.record(f.expected, 1));
  REQUIRE_FALSE(f.adapter.try_dispatch(f.target, {}));
  accepted(f.adapter, f.target);
}
TEST_CASE("Multinode replay does not advance on altered sequence", "[message][multinode][security]") {
  PeerFixture f;
  auto r = f.source.record(f.expected, 1);
  r.envelope->sequence = std::numeric_limits<std::uint64_t>::max();
  f.source.records.push_back(r);
  refused(f.adapter, f.target);
  f.source.records.push_back(f.source.record(f.expected, 1));
  accepted(f.adapter, f.target);
}

// Slice 16: replay cache backpressure must not evict prior session state.
TEST_CASE("Multinode replay full source refuses new session without evicting old state", "[message][multinode][bounds]") {
  PeerFixture f;
  SessionSource source({f.sender, f.worker}, f.target, {1, 32});
  const MultinodeSessionIdentity second{"root-A", "peer-A", "session-2"};
  MultinodeMessageAdmission a(f.tree, source, f.expected, {f.sender, f.worker}, f.routes);
  MultinodeMessageAdmission b(f.tree, source, second, {f.sender, f.worker}, f.routes);
  source.records.push_back(source.record(f.expected, 1));
  accepted(a, f.target);
  source.records.push_back(source.record(second, 1));
  refused(b, f.target);
  source.records.push_back(source.record(f.expected, 1));
  refused(a, f.target);
  source.records.push_back(source.record(f.expected, 2));
  accepted(a, f.target);
  source.records.push_back(source.record(second, 2));
  refused(b, f.target);
}
TEST_CASE("Multinode replay zero session capacity denies verified records", "[message][multinode][bounds]") {
  PeerFixture f;
  SessionSource source({f.sender, f.worker}, f.target, {0, 32});
  MultinodeMessageAdmission a(f.tree, source, f.expected, {f.sender, f.worker}, f.routes);
  source.records.push_back(source.record(f.expected, 1));
  refused(a, f.target);
  REQUIRE(source.reads == 1);
}
TEST_CASE("Multinode replay bounds every retained identity component", "[message][multinode][bounds]") {
  PeerFixture f;
  SessionSource source({f.sender, f.worker}, f.target, {1, 4});
  for (const auto& identity : {MultinodeSessionIdentity{"12345", "p", "s"}, {"r", "12345", "s"}, {"r", "p", "12345"}}) {
    MultinodeMessageAdmission a(f.tree, source, identity, {f.sender, f.worker}, f.routes);
    source.records.push_back(source.record(identity, 1));
    refused(a, f.target);
  }
  const MultinodeSessionIdentity exact{"1234", "1234", "1234"};
  MultinodeMessageAdmission a(f.tree, source, exact, {f.sender, f.worker}, f.routes);
  source.records.push_back(source.record(exact, 1));
  accepted(a, f.target);
}
TEST_CASE("Multinode replay invalid evidence does not exhaust limited cache", "[message][multinode][bounds]") {
  PeerFixture f;
  SessionSource source({f.sender, f.worker}, f.target, {1, 32});
  const MultinodeSessionIdentity second{"root-A", "peer-A", "session-2"};
  MultinodeMessageAdmission a(f.tree, source, f.expected, {f.sender, f.worker}, f.routes);
  MultinodeMessageAdmission b(f.tree, source, second, {f.sender, f.worker}, f.routes);
  auto invalid = source.record(second, 1);
  invalid.verified_envelope.reset();
  source.records.push_back(invalid);
  refused(b, f.target);
  source.records.push_back(source.record(f.expected, 1));
  accepted(a, f.target);
}

// Slice 03: a single source owns its replay history and admits at most one
// in-flight dispatch, including receive, policy checks and callback unwind.
namespace {
using namespace std::chrono_literals;
class HookSource final : public MultinodeSessionSource {
 public:
  std::atomic<unsigned> reads{0};
  std::function<void()> first_receive;
  MultinodeReceivedMessage record;
  explicit HookSource(MultinodeReceivedMessage value) : record(std::move(value)) {}
  std::optional<MultinodeReceivedMessage> receive() override {
    if (reads.fetch_add(1) != 0) return std::nullopt;
    first_receive();
    return record;
  }
};
}
TEST_CASE("Multinode source replay ownership cannot be copied", "[message][multinode][ownership]") {
  // Runtime trait assertions keep RED compile-ready, without cloning a live source.
  REQUIRE_FALSE(std::is_copy_constructible_v<SessionSource>);
  REQUIRE_FALSE(std::is_copy_assignable_v<SessionSource>);
}
TEST_CASE("Multinode source replay ownership cannot be moved", "[message][multinode][ownership]") {
  REQUIRE_FALSE(std::is_move_constructible_v<SessionSource>);
  REQUIRE_FALSE(std::is_move_assignable_v<SessionSource>);
}
TEST_CASE("Multinode source rejects reentrant dispatch during receive across adapters", "[message][multinode][concurrency]") {
  PeerFixture f;
  HookSource source(f.source.record(f.expected, 1));
  MultinodeMessageAdmission outer(f.tree, source, f.expected, {f.sender, f.worker}, f.routes);
  MultinodeMessageAdmission inner(f.tree, source, f.expected, {f.sender, f.worker}, f.routes);
  bool nested = true;
  unsigned inner_calls = 0;
  source.first_receive = [&] { nested = inner.try_dispatch(f.target, [&](const Message&) { ++inner_calls; }); };
  accepted(outer, f.target);
  REQUIRE_FALSE(nested);
  REQUIRE(inner_calls == 0);
  REQUIRE(source.reads.load() == 1);
}
TEST_CASE("Multinode source refuses overlapping dispatch while receive is in flight", "[message][multinode][concurrency]") {
  PeerFixture f;
  HookSource source(f.source.record(f.expected, 1));
  MultinodeMessageAdmission outer(f.tree, source, f.expected, {f.sender, f.worker}, f.routes);
  MultinodeMessageAdmission contender(f.tree, source, f.expected, {f.sender, f.worker}, f.routes);
  std::promise<void> entered, release;
  auto entry = entered.get_future();
  auto resume = release.get_future();
  source.first_receive = [&] { entered.set_value(); if (resume.wait_for(3s) != std::future_status::ready) throw std::runtime_error("test release deadline"); };
  auto first = std::async(std::launch::async, [&] { return outer.try_dispatch(f.target, [](const Message&) {}); });
  const bool started = entry.wait_for(2s) == std::future_status::ready;
  if (!started) { release.set_value(); (void)first.get(); FAIL("receive did not start"); }
  auto second = std::async(std::launch::async, [&] { return contender.try_dispatch(f.target, [](const Message&) {}); });
  const bool prompt = second.wait_for(500ms) == std::future_status::ready;
  release.set_value();
  const bool delivered = first.get();
  const bool overlapping = second.get();
  REQUIRE(prompt);
  REQUIRE(delivered);
  REQUIRE_FALSE(overlapping);
  REQUIRE(source.reads.load() == 1);
}
TEST_CASE("Multinode same adapter reentrancy leaves the next record untouched", "[message][multinode][concurrency]") {
  PeerFixture f;
  f.source.push(f.expected);
  f.source.push(f.expected);
  bool nested = true;
  unsigned calls = 0;
  REQUIRE(f.adapter.try_dispatch(f.target, [&](const Message&) {
    nested = f.adapter.try_dispatch(f.target, [&](const Message&) { ++calls; });
  }));
  REQUIRE_FALSE(nested);
  REQUIRE(calls == 0);
  REQUIRE(f.source.reads == 1);
  accepted(f.adapter, f.target);
}
TEST_CASE("Multinode rebound adapter cannot consume replay while another callback is active", "[message][multinode][concurrency]") {
  PeerFixture f;
  MultinodeMessageAdmission other(f.tree, f.source, f.expected, {f.sender, f.worker}, f.routes);
  f.source.records.push_back(f.source.record(f.expected, 1));
  // The competing call would reject this replay before taking the tree gate,
  // even in RED. It must not consume it while the outer callback owns dispatch.
  f.source.records.push_back(f.source.record(f.expected, 1));
  f.source.records.push_back(f.source.record(f.expected, 2));
  std::promise<void> entered, release;
  auto entry = entered.get_future();
  auto resume = release.get_future();
  auto first = std::async(std::launch::async, [&] {
    return f.adapter.try_dispatch(f.target, [&](const Message&) { entered.set_value(); if (resume.wait_for(3s) != std::future_status::ready) throw std::runtime_error("test release deadline"); });
  });
  const bool started = entry.wait_for(2s) == std::future_status::ready;
  if (!started) { release.set_value(); (void)first.get(); FAIL("callback did not start"); }
  auto second = std::async(std::launch::async, [&] { return other.try_dispatch(f.target, [](const Message&) {}); });
  const bool prompt = second.wait_for(500ms) == std::future_status::ready;
  release.set_value();
  const bool delivered = first.get();
  const bool overlapping = second.get();
  REQUIRE(prompt);
  REQUIRE(delivered);
  REQUIRE_FALSE(overlapping);
  REQUIRE(f.source.reads == 1);
  refused(other, f.target);
  accepted(other, f.target);
}
TEST_CASE("Multinode source releases dispatch ownership on a receive exception", "[message][multinode][concurrency]") {
  PeerFixture f;
  HookSource source(f.source.record(f.expected, 1));
  MultinodeMessageAdmission adapter(f.tree, source, f.expected, {f.sender, f.worker}, f.routes);
  source.first_receive = [] { throw std::runtime_error("receive"); };
  bool threw = false;
  try { (void)adapter.try_dispatch(f.target, [](const Message&) {}); }
  catch (const std::runtime_error& e) { threw = std::string(e.what()) == "receive"; }
  REQUIRE(threw);
  refused(adapter, f.target);
  REQUIRE(source.reads.load() == 2);
}
TEST_CASE("Multinode independent sources permit nested delivery on the same tree", "[message][multinode][concurrency]") {
  PeerFixture f;
  SessionSource independent({f.sender, f.worker}, f.target);
  const MultinodeSessionIdentity session{"root-A", "peer-A", "session-independent"};
  MultinodeMessageAdmission other(f.tree, independent, session, {f.sender, f.worker}, f.routes);
  f.source.push(f.expected);
  independent.push(session);
  bool nested = false;
  REQUIRE(f.adapter.try_dispatch(f.target, [&](const Message&) {
    nested = other.try_dispatch(f.target, [](const Message&) {});
  }));
  REQUIRE(nested);
  REQUIRE(f.source.reads == 1);
  REQUIRE(independent.reads == 1);
}
TEST_CASE("Multinode callback exception leaves replay consumed and the source reusable", "[message][multinode][concurrency]") {
  PeerFixture f;
  MultinodeMessageAdmission other(f.tree, f.source, f.expected, {f.sender, f.worker}, f.routes);
  f.source.records.push_back(f.source.record(f.expected, 1));
  f.source.records.push_back(f.source.record(f.expected, 1));
  f.source.records.push_back(f.source.record(f.expected, 2));
  bool threw = false;
  try { (void)f.adapter.try_dispatch(f.target, [](const Message&) { throw std::runtime_error("callback"); }); }
  catch (const std::runtime_error& e) { threw = std::string(e.what()) == "callback"; }
  REQUIRE(threw);
  refused(other, f.target);
  accepted(other, f.target);
  REQUIRE(f.source.reads == 3);
}

// Slice 06: retained identity bytes are distinct from session count and per-component limits.
TEST_CASE("Multinode replay zero aggregate identity bytes denies verified records", "[message][multinode][bounds][hardening]") {
  PeerFixture f;
  SessionSource source({f.sender, f.worker}, f.target, {8, 32, 0});
  MultinodeMessageAdmission a(f.tree, source, f.expected, {f.sender, f.worker}, f.routes);
  source.records.push_back(source.record(f.expected, 1));
  refused(a, f.target);
  REQUIRE(source.reads == 1);
}
TEST_CASE("Multinode replay aggregate identity bound counts all three binary components", "[message][multinode][bounds][hardening]") {
  PeerFixture f;
  SessionSource source({f.sender, f.worker}, f.target, {8, 32, 6});
  const MultinodeSessionIdentity large{std::string("r\0", 2), "pp", "sss"}, exact{std::string("r\0", 2), "pp", "ss"};
  MultinodeMessageAdmission a(f.tree, source, large, {f.sender, f.worker}, f.routes);
  MultinodeMessageAdmission b(f.tree, source, exact, {f.sender, f.worker}, f.routes);
  source.records.push_back(source.record(large, 1)); refused(a, f.target);
  source.records.push_back(source.record(exact, 1)); accepted(b, f.target);
}
TEST_CASE("Multinode replay byte saturation across sessions never evicts or blocks existing progress", "[message][multinode][bounds][hardening]") {
  PeerFixture f;
  SessionSource source({f.sender, f.worker}, f.target, {8, 32, 6});
  const MultinodeSessionIdentity first{"r", "p", "1"}, second{"r", "p", "2"}, third{"r", "p", "3"};
  MultinodeMessageAdmission a(f.tree, source, first, {f.sender, f.worker}, f.routes);
  MultinodeMessageAdmission b(f.tree, source, second, {f.sender, f.worker}, f.routes);
  MultinodeMessageAdmission c(f.tree, source, third, {f.sender, f.worker}, f.routes);
  source.records.push_back(source.record(first, 1)); accepted(a, f.target);
  source.records.push_back(source.record(second, 1)); accepted(b, f.target);
  source.records.push_back(source.record(third, 1)); refused(c, f.target);
  MultinodeMessageAdmission rebound(f.tree, source, first, {f.sender, f.worker}, f.routes);
  source.records.push_back(source.record(first, 1)); refused(rebound, f.target);
  source.records.push_back(source.record(first, 2)); accepted(rebound, f.target);
  source.records.push_back(source.record(second, 2)); accepted(b, f.target);
  source.records.push_back(source.record(third, 2)); refused(c, f.target);
}
TEST_CASE("Multinode logical denial still consumes aggregate replay identity budget", "[message][multinode][bounds][hardening]") {
  PeerFixture f;
  SessionSource source({f.sender, f.worker}, f.target, {8, 32, 3});
  const MultinodeSessionIdentity first{"r", "p", "1"}, second{"r", "p", "2"};
  MultinodeMessageAdmission denied(f.tree, source, first, {f.sender, f.worker});
  MultinodeMessageAdmission a(f.tree, source, first, {f.sender, f.worker}, f.routes);
  MultinodeMessageAdmission b(f.tree, source, second, {f.sender, f.worker}, f.routes);
  source.records.push_back(source.record(first, 1)); refused(denied, f.target);
  source.records.push_back(source.record(second, 1)); refused(b, f.target);
  source.records.push_back(source.record(first, 1)); refused(a, f.target);
  source.records.push_back(source.record(first, 2)); accepted(a, f.target);
}
TEST_CASE("Multinode invalid evidence does not occupy aggregate replay identity bytes", "[message][multinode][bounds][hardening]") {
  PeerFixture f;
  SessionSource source({f.sender, f.worker}, f.target, {8, 32, 3});
  const MultinodeSessionIdentity first{"r", "p", "1"}, second{"r", "p", "2"};
  MultinodeMessageAdmission a(f.tree, source, first, {f.sender, f.worker}, f.routes);
  MultinodeMessageAdmission b(f.tree, source, second, {f.sender, f.worker}, f.routes);
  auto invalid = source.record(first, 1);
  invalid.verified_envelope.reset();
  source.records.push_back(std::move(invalid)); refused(a, f.target);
  source.records.push_back(source.record(second, 1)); accepted(b, f.target);
}

TEST_CASE("Verified source forwarding preserves exact bound identity and binary payload", "[message][multinode][routing]") {
  PeerFixture f;
  const Message binary{std::string("q\0x",3),{0,255,1}};
  MessageAdmissionQueue queue(f.tree,f.routes);
  f.source.push(f.expected,binary);
  REQUIRE(f.adapter.try_enqueue(f.target,queue));
  REQUIRE(f.source.reads == 1);
  REQUIRE(queue.try_dispatch([&](const QueuedMessageMetadata& meta,const Message& msg) {
    REQUIRE(meta.sender.domain == f.sender); REQUIRE(meta.sender.worker == f.worker);
    REQUIRE(meta.target == f.target); REQUIRE_FALSE(meta.broker.has_value());
    REQUIRE(msg.topic == binary.topic); REQUIRE(msg.body == binary.body);
  }) == QueueDispatchResult::delivered);
}
TEST_CASE("Verified source rejects a foreign FIFO without consuming the record", "[message][multinode][routing]") {
  PeerFixture f, foreign;
  MessageAdmissionQueue wrong(foreign.tree,foreign.routes), right(f.tree,f.routes);
  f.source.push(f.expected);
  REQUIRE_FALSE(f.adapter.try_enqueue(f.target,wrong));
  REQUIRE(f.source.reads == 0);
  REQUIRE(wrong.try_dispatch([](const QueuedMessageMetadata&,const Message&) {}) == QueueDispatchResult::empty);
  REQUIRE(f.adapter.try_enqueue(f.target,right));
  REQUIRE(f.source.reads == 1);
}
TEST_CASE("Verified source forwarding consumes a denied queue route without replay authority", "[message][multinode][routing]") {
  PeerFixture f;
  MessageAdmissionQueue denied(f.tree), allowed(f.tree,f.routes);
  f.source.records.push_back(f.source.record(f.expected,1));
  REQUIRE_FALSE(f.adapter.try_enqueue(f.target,denied));
  REQUIRE(f.source.reads == 1);
  REQUIRE(denied.try_dispatch([](const QueuedMessageMetadata&,const Message&) {}) == QueueDispatchResult::empty);
  f.source.records.push_back(f.source.record(f.expected,1));
  REQUIRE_FALSE(f.adapter.try_enqueue(f.target,allowed));
  f.source.records.push_back(f.source.record(f.expected,2));
  REQUIRE(f.adapter.try_enqueue(f.target,allowed));
  REQUIRE(allowed.try_dispatch([](const QueuedMessageMetadata&,const Message&) {}) == QueueDispatchResult::delivered);
  REQUIRE(allowed.try_dispatch([](const QueuedMessageMetadata&,const Message&) {}) == QueueDispatchResult::empty);
}
TEST_CASE("Verified source forwarding rejects forged evidence without spending a valid sequence", "[message][multinode][routing]") {
  PeerFixture f;
  MessageAdmissionQueue queue(f.tree,f.routes);
  auto forged = f.source.record(f.expected,1);
  forged.message.body.push_back(4);
  f.source.records.push_back(std::move(forged));
  REQUIRE_FALSE(f.adapter.try_enqueue(f.target,queue));
  REQUIRE(f.source.reads == 1);
  REQUIRE(queue.try_dispatch([](const QueuedMessageMetadata&,const Message&) {}) == QueueDispatchResult::empty);
  f.source.records.push_back(f.source.record(f.expected,1));
  REQUIRE(f.adapter.try_enqueue(f.target,queue));
  REQUIRE(queue.try_dispatch([](const QueuedMessageMetadata&,const Message&) {}) == QueueDispatchResult::delivered);
}
