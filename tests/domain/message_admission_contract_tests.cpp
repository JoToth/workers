#include <catch2/catch_test_macros.hpp>

#include <Workers/runtime/message_admission.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <future>
#include <stdexcept>
#include <functional>
#include <string>
#include <optional>
#include <vector>

using Workers::Queue::Message;
using Workers::runtime::DomainTree;
using Workers::runtime::MessageAdmission;
using Workers::runtime::MessageRoute;

TEST_CASE("Policy messaging delivers from an owned in-domain worker",
          "[message][admission][baseline]") {
  DomainTree tree;
  const auto domain = tree.create_child(tree.root());
  REQUIRE(domain.has_value());
  const auto worker = tree.attach_worker(*domain);
  REQUIRE(worker.has_value());
  const Message message{"owned-topic", std::vector<std::uint8_t>{1, 2, 3}};
  std::optional<Message> delivered;
  MessageAdmission adapter(tree);
  REQUIRE(adapter.deliver(*domain, *worker, *domain, message,
                          [&](const Message& value) { delivered = value; }));
  REQUIRE(delivered.has_value());
  REQUIRE(delivered->topic == message.topic);
  REQUIRE(delivered->body == message.body);
}

TEST_CASE("Policy messaging refuses a worker impersonating another live domain",
          "[message][admission][identity]") {
  DomainTree tree;
  const auto sender_domain = tree.create_child(tree.root());
  const auto claimed_domain = tree.create_child(tree.root());
  REQUIRE(sender_domain.has_value());
  REQUIRE(claimed_domain.has_value());
  const auto sender_worker = tree.attach_worker(*sender_domain);
  REQUIRE(sender_worker.has_value());

  bool delivered = false;
  const Message message{"spoofed-topic", std::vector<std::uint8_t>{4, 5}};
  MessageAdmission adapter(tree);
  const bool accepted = adapter.deliver(*claimed_domain, *sender_worker,
                                        *claimed_domain, message,
                                        [&](const Message&) { delivered = true; });
  REQUIRE_FALSE(delivered);
  REQUIRE_FALSE(accepted);
}

namespace {
using Workers::runtime::DomainHandle;
using Workers::runtime::WorkerHandle;
void require_rejected(const MessageAdmission& adapter, DomainHandle sender,
                      WorkerHandle worker, DomainHandle target) {
  unsigned calls = 0;
  const Message message{"invalid-handle", {1, 2}};
  const bool accepted = adapter.deliver(sender, worker, target, message,
                                        [&](const Message&) { ++calls; });
  REQUIRE(calls == 0);
  REQUIRE_FALSE(accepted);
}
}

TEST_CASE("Policy messaging rejects torn-down and reused sender identities",
          "[message][admission][handles]") {
  DomainTree tree;
  const auto old = tree.create_child(tree.root());
  REQUIRE(old.has_value());
  const auto old_worker = tree.attach_worker(*old);
  REQUIRE(old_worker.has_value());
  REQUIRE(tree.stop_subtree(*old));
  MessageAdmission adapter(tree, {{*old, tree.root()}});
  require_rejected(adapter, *old, *old_worker, tree.root());
  const auto fresh = tree.create_child(tree.root());
  REQUIRE(fresh.has_value());
  const auto fresh_worker = tree.attach_worker(*fresh);
  REQUIRE(fresh_worker.has_value());
  REQUIRE(*fresh != *old);
  REQUIRE(*fresh_worker != *old_worker);
  require_rejected(adapter, *fresh, *old_worker, *fresh);
  require_rejected(adapter, *old, *fresh_worker, *fresh);
  unsigned calls = 0;
  REQUIRE(adapter.deliver(*fresh, *fresh_worker, *fresh, Message{"fresh", {}},
                          [&](const Message&) { ++calls; }));
  REQUIRE(calls == 1);
}

TEST_CASE("Policy messaging rejects foreign sender identities",
          "[message][admission][handles]") {
  DomainTree tree;
  DomainTree foreign;
  const auto local_worker = tree.attach_worker(tree.root());
  const auto foreign_worker = foreign.attach_worker(foreign.root());
  REQUIRE(local_worker.has_value());
  REQUIRE(foreign_worker.has_value());
  MessageAdmission adapter(tree, {{foreign.root(), tree.root()}});
  require_rejected(adapter, tree.root(), *foreign_worker, tree.root());
  require_rejected(adapter, foreign.root(), *local_worker, tree.root());
  require_rejected(adapter, foreign.root(), *foreign_worker, tree.root());
}

TEST_CASE("Policy messaging rejects a foreign target despite valid sender ownership",
          "[message][admission][handles]") {
  DomainTree tree;
  DomainTree foreign;
  const auto worker = tree.attach_worker(tree.root());
  REQUIRE(worker.has_value());
  require_rejected(MessageAdmission(tree, {{tree.root(), foreign.root()}}), tree.root(), *worker, foreign.root());
}

TEST_CASE("Policy messaging rejects a stopped target despite valid sender ownership",
          "[message][admission][handles]") {
  DomainTree tree;
  const auto target = tree.create_child(tree.root());
  const auto worker = tree.attach_worker(tree.root());
  REQUIRE(target.has_value());
  REQUIRE(worker.has_value());
  REQUIRE(tree.stop_subtree(*target));
  require_rejected(MessageAdmission(tree, {{tree.root(), *target}}), tree.root(), *worker, *target);
}

TEST_CASE("Policy messaging rejects a stale target after slot reuse",
          "[message][admission][handles]") {
  DomainTree tree;
  const auto target = tree.create_child(tree.root());
  const auto worker = tree.attach_worker(tree.root());
  REQUIRE(target.has_value());
  REQUIRE(worker.has_value());
  REQUIRE(tree.stop_subtree(*target));
  const auto replacement = tree.create_child(tree.root());
  REQUIRE(replacement.has_value());
  REQUIRE(*replacement != *target);
  require_rejected(MessageAdmission(tree, {{tree.root(), *target}}), tree.root(), *worker, *target);
}


TEST_CASE("Policy messaging preserves exact binary payload and topic",
          "[message][admission][payload]") {
  DomainTree tree;
  const auto domain = tree.create_child(tree.root());
  REQUIRE(domain.has_value());
  const auto worker = tree.attach_worker(*domain);
  REQUIRE(worker.has_value());
  const Message message{std::string{"topic\0suffix", 12}, {0, 1, 127, 128, 255, 0}};
  unsigned calls = 0;
  std::optional<Message> received;
  REQUIRE(MessageAdmission(tree).deliver(*domain, *worker, *domain, message,
      [&](const Message& value) { ++calls; received = value; }));
  REQUIRE(calls == 1);
  REQUIRE(received.has_value());
  REQUIRE(received->topic == message.topic);
  REQUIRE(received->body == message.body);
  const Message empty{"", {}};
  REQUIRE(MessageAdmission(tree).deliver(*domain, *worker, *domain, empty,
      [&](const Message& value) { ++calls; received = value; }));
  REQUIRE(calls == 2);
  REQUIRE(received->topic.empty());
  REQUIRE(received->body.empty());
}

TEST_CASE("Policy messaging rejects an empty callback without throwing",
          "[message][admission][callback]") {
  DomainTree tree;
  const auto worker = tree.attach_worker(tree.root());
  REQUIRE(worker.has_value());
  const std::function<void(const Message&)> callback;
  bool threw = false;
  bool accepted = false;
  try {
    accepted = MessageAdmission(tree).deliver(tree.root(), *worker, tree.root(),
                                              Message{"empty-callback", {1}}, callback);
  } catch (const std::bad_function_call&) {
    threw = true;
  }
  REQUIRE_FALSE(threw);
  REQUIRE_FALSE(accepted);
}

namespace {
struct CallbackFailure { int code; };
}

TEST_CASE("Policy messaging propagates callback failure without retrying",
          "[message][admission][callback]") {
  DomainTree tree;
  const auto worker = tree.attach_worker(tree.root());
  REQUIRE(worker.has_value());
  unsigned calls = 0;
  std::optional<int> error;
  try {
    (void)MessageAdmission(tree).deliver(tree.root(), *worker, tree.root(),
        Message{"throwing-callback", {}}, [&](const Message&) {
          ++calls;
          throw CallbackFailure{42};
        });
  } catch (const CallbackFailure& failure) {
    error = failure.code;
  }
  REQUIRE(calls == 1);
  REQUIRE(error.has_value());
  REQUIRE(*error == 42);
}

TEST_CASE("Policy messaging never invokes a failing callback for invalid identities",
          "[message][admission][callback]") {
  DomainTree tree;
  DomainTree foreign;
  const auto worker = tree.attach_worker(tree.root());
  const auto other = tree.create_child(tree.root());
  REQUIRE(worker.has_value());
  REQUIRE(other.has_value());
  unsigned calls = 0;
  const auto callback = [&](const Message&) {
    ++calls;
    throw CallbackFailure{42};
  };
  const Message message{"rejected", {255}};
  const MessageAdmission adapter(tree, {{tree.root(), foreign.root()}});
  REQUIRE_FALSE(adapter.deliver(*other, *worker, *other, message, callback));
  REQUIRE_FALSE(adapter.deliver(tree.root(), *worker, foreign.root(), message, callback));
  REQUIRE(calls == 0);
}


// Slice 04: sender permission is independent of valid identity and other rights.
namespace {
using Workers::runtime::Capability;
using Workers::runtime::CapabilitySet;
using C = Capability;

void require_send_allowed(DomainTree& tree, DomainHandle domain) {
  const auto worker = tree.attach_worker(domain);
  REQUIRE(worker.has_value());
  unsigned calls = 0;
  REQUIRE(MessageAdmission(tree).deliver(domain, *worker, domain,
      Message{"authorized-send", {42}}, [&](const Message&) { ++calls; }));
  REQUIRE(calls == 1);
}

void require_send_denied(DomainTree& tree, DomainHandle domain) {
  const auto rights = tree.effective_capabilities(domain);
  REQUIRE(rights.has_value());
  REQUIRE_FALSE(rights->contains(C::message_send));
  const auto worker = tree.attach_worker(domain);
  REQUIRE(worker.has_value());
  REQUIRE(tree.owns_worker(domain, *worker));
  REQUIRE(tree.is_live(domain));
  require_rejected(MessageAdmission(tree), domain, *worker, domain);
}
}

TEST_CASE("Policy messaging root and legacy child have sender authority",
          "[message][admission][capability]") {
  DomainTree tree;
  const auto root_rights = tree.effective_capabilities(tree.root());
  REQUIRE(root_rights.has_value());
  REQUIRE(root_rights->contains(C::message_send));
  require_send_allowed(tree, tree.root());
  const auto child = tree.create_child(tree.root());
  REQUIRE(child.has_value());
  const auto rights = tree.effective_capabilities(*child);
  REQUIRE(rights.has_value());
  REQUIRE(*rights == *root_rights);
  require_send_allowed(tree, *child);
}

TEST_CASE("Policy messaging permits explicit bounded sender grants without other rights",
          "[message][admission][capability]") {
  DomainTree tree;
  const auto parent_grant = CapabilitySet::of({C::create_domain, C::message_send});
  const auto parent = tree.create_child(tree.root(), parent_grant);
  REQUIRE(parent.has_value()); // granting sender authority is itself a Slice 04 contract
  REQUIRE(tree.effective_capabilities(*parent) == parent_grant);
  const auto send_only = CapabilitySet::of({C::message_send});
  const auto child = tree.create_child(*parent, send_only);
  REQUIRE(child.has_value());
  REQUIRE(tree.effective_capabilities(*child) == send_only);
  require_send_allowed(tree, *parent);
  require_send_allowed(tree, *child);
  REQUIRE_FALSE(tree.create_child(*parent, CapabilitySet::of({C::message_send, C::host_api})).has_value());
}

TEST_CASE("Policy messaging denies a live owned sender with an empty grant",
          "[message][admission][capability]") {
  DomainTree tree;
  const auto domain = tree.create_child(tree.root(), CapabilitySet::of({}));
  REQUIRE(domain.has_value());
  require_send_denied(tree, *domain);
}

TEST_CASE("Policy messaging unrelated capabilities do not authorize a sender",
          "[message][admission][capability]") {
  DomainTree tree;
  const auto domain = tree.create_child(tree.root(), CapabilitySet::of({
      C::create_domain, C::filesystem_read, C::filesystem_write,
      C::network_egress, C::host_api, C::process_spawn}));
  REQUIRE(domain.has_value());
  require_send_denied(tree, *domain);
}

TEST_CASE("Policy messaging missing sender authority cannot be redelegated",
          "[message][admission][capability]") {
  DomainTree tree;
  const auto restricted = tree.create_child(tree.root(), CapabilitySet::of({C::create_domain}));
  REQUIRE(restricted.has_value());
  REQUIRE_FALSE(tree.create_child(*restricted, CapabilitySet::of({C::message_send})).has_value());
  REQUIRE_FALSE(tree.create_child(*restricted,
      CapabilitySet::of({C::create_domain, C::message_send})).has_value());
  const auto nested = tree.create_child(*restricted, CapabilitySet::of({C::create_domain}));
  REQUIRE(nested.has_value());
  REQUIRE_FALSE(tree.create_child(*nested, CapabilitySet::of({C::message_send})).has_value());
}

TEST_CASE("Policy messaging legacy inheritance cannot restore missing sender authority",
          "[message][admission][capability]") {
  DomainTree tree;
  const auto restricted = tree.create_child(tree.root(), CapabilitySet::of({C::create_domain}));
  REQUIRE(restricted.has_value());
  const auto child = tree.create_child(*restricted);
  REQUIRE(child.has_value());
  REQUIRE(tree.effective_capabilities(*child) == tree.effective_capabilities(*restricted));
  require_send_denied(tree, *child);
}

// Slice 05: cross-domain receive authority belongs to the exact target.
// Same-domain delivery retains the Slice 04 send-only contract.
namespace {
void require_cross_domain_delivery(const DomainTree& tree, DomainHandle sender,
                                   WorkerHandle worker, DomainHandle target) {
  REQUIRE(sender != target);
  const Message message{"cross-domain", {0, 42, 255}};
  unsigned calls = 0;
  std::optional<Message> received;
  REQUIRE(MessageAdmission(tree, {{sender, target}}).deliver(sender, worker, target, message,
      [&](const Message& value) { ++calls; received = value; }));
  REQUIRE(calls == 1);
  REQUIRE(received.has_value());
  REQUIRE(received->topic == message.topic);
  REQUIRE(received->body == message.body);
}

void require_receive_denied(DomainTree& tree, CapabilitySet target_grant) {
  const auto sender = tree.create_child(tree.root(), CapabilitySet::of({C::message_send}));
  const auto target = tree.create_child(tree.root(), target_grant);
  REQUIRE(sender.has_value());
  REQUIRE(target.has_value());
  REQUIRE(*sender != *target);
  REQUIRE(tree.effective_capabilities(*target) == target_grant);
  REQUIRE_FALSE(target_grant.contains(C::message_receive));
  const auto worker = tree.attach_worker(*sender);
  REQUIRE(worker.has_value());
  REQUIRE(tree.owns_worker(*sender, *worker));
  REQUIRE(tree.is_live(*target));
  require_rejected(MessageAdmission(tree, {{*sender, *target}}), *sender, *worker, *target);
}
}

TEST_CASE("Policy messaging root and legacy child have receiver authority",
          "[message][admission][receiver]") {
  DomainTree tree;
  const auto root_rights = tree.effective_capabilities(tree.root());
  REQUIRE(root_rights.has_value());
  REQUIRE(root_rights->contains(C::message_receive));
  const auto target = tree.create_child(tree.root());
  REQUIRE(target.has_value());
  REQUIRE(tree.effective_capabilities(*target) == root_rights);
  const auto worker = tree.attach_worker(tree.root());
  REQUIRE(worker.has_value());
  require_cross_domain_delivery(tree, tree.root(), *worker, *target);
}

TEST_CASE("Policy messaging permits bounded receive-only grants without granting send authority",
          "[message][admission][receiver]") {
  DomainTree tree;
  const auto parent_grant = CapabilitySet::of({C::create_domain, C::message_receive});
  const auto parent = tree.create_child(tree.root(), parent_grant);
  REQUIRE(parent.has_value());
  REQUIRE(tree.effective_capabilities(*parent) == parent_grant);
  const auto receive_only = CapabilitySet::of({C::message_receive});
  const auto target = tree.create_child(*parent, receive_only);
  REQUIRE(target.has_value());
  REQUIRE(tree.effective_capabilities(*target) == receive_only);
  REQUIRE_FALSE(tree.create_child(*parent,
      CapabilitySet::of({C::message_receive, C::message_send})).has_value());
  const auto sender = tree.attach_worker(tree.root());
  const auto receiver = tree.attach_worker(*target);
  REQUIRE(sender.has_value());
  REQUIRE(receiver.has_value());
  require_cross_domain_delivery(tree, tree.root(), *sender, *target);
  require_rejected(MessageAdmission(tree, {{*target, tree.root()}}), *target, *receiver, tree.root());
}

TEST_CASE("Policy messaging denies cross-domain delivery to an empty receiver grant",
          "[message][admission][receiver]") {
  DomainTree tree;
  require_receive_denied(tree, CapabilitySet::of({}));
}

TEST_CASE("Policy messaging sender capability alone cannot authorize a cross-domain receiver",
          "[message][admission][receiver]") {
  DomainTree tree;
  require_receive_denied(tree, CapabilitySet::of({C::message_send}));
}

TEST_CASE("Policy messaging unrelated capabilities cannot authorize a cross-domain receiver",
          "[message][admission][receiver]") {
  DomainTree tree;
  require_receive_denied(tree, CapabilitySet::of({C::create_domain, C::filesystem_read,
      C::filesystem_write, C::network_egress, C::host_api, C::process_spawn}));
}

TEST_CASE("Policy messaging receiver authority cannot be borrowed from an ancestor or sibling",
          "[message][admission][receiver][scope]") {
  DomainTree tree;
  const auto parent = tree.create_child(tree.root());
  REQUIRE(parent.has_value());
  const auto denied = tree.create_child(*parent, CapabilitySet::of({C::message_send}));
  const auto allowed = tree.create_child(*parent);
  REQUIRE(denied.has_value());
  REQUIRE(allowed.has_value());
  const auto worker = tree.attach_worker(tree.root());
  REQUIRE(worker.has_value());
  require_rejected(MessageAdmission(tree, {{tree.root(), *denied}}), tree.root(), *worker, *denied);
  const auto parent_rights = tree.effective_capabilities(*parent);
  const auto allowed_rights = tree.effective_capabilities(*allowed);
  REQUIRE(parent_rights.has_value());
  REQUIRE(allowed_rights.has_value());
  REQUIRE(parent_rights->contains(C::message_receive));
  REQUIRE(allowed_rights->contains(C::message_receive));
  require_cross_domain_delivery(tree, tree.root(), *worker, *allowed);
  require_rejected(MessageAdmission(tree, {{tree.root(), *denied}}), tree.root(), *worker, *denied);
}

TEST_CASE("Policy messaging missing receiver authority cannot be redelegated or inherited",
          "[message][admission][receiver]") {
  DomainTree tree;
  const auto restricted = tree.create_child(tree.root(),
      CapabilitySet::of({C::create_domain, C::message_send}));
  REQUIRE(restricted.has_value());
  REQUIRE_FALSE(tree.create_child(*restricted, CapabilitySet::of({C::message_receive})).has_value());
  const auto nested = tree.create_child(*restricted);
  REQUIRE(nested.has_value());
  const auto rights = tree.effective_capabilities(*nested);
  REQUIRE(rights.has_value());
  REQUIRE_FALSE(rights->contains(C::message_receive));
  REQUIRE_FALSE(tree.create_child(*nested, CapabilitySet::of({C::message_receive})).has_value());
  require_send_allowed(tree, *nested); // prior in-domain send-only contract remains valid
}

// Slice 06: only exact, directed, host-configured pairs allow cross-domain
// delivery. Explicit routes do not replace identity or capability checks.
namespace {
struct RouteFixture {
  DomainTree tree;
  DomainHandle root = tree.root();
  DomainHandle a = make_child(root);
  DomainHandle b = make_child(root);
  DomainHandle nested = make_child(a);

  DomainHandle make_child(DomainHandle parent) {
    const auto child = tree.create_child(parent);
    REQUIRE(child.has_value());
    return *child;
  }

  WorkerHandle sender(DomainHandle from, DomainHandle to) {
    REQUIRE(tree.is_live(from));
    REQUIRE(tree.is_live(to));
    const auto send_rights = tree.effective_capabilities(from);
    const auto receive_rights = tree.effective_capabilities(to);
    REQUIRE(send_rights.has_value());
    REQUIRE(receive_rights.has_value());
    REQUIRE(send_rights->contains(C::message_send));
    REQUIRE(receive_rights->contains(C::message_receive));
    const auto worker = tree.attach_worker(from);
    REQUIRE(worker.has_value());
    REQUIRE(tree.owns_worker(from, *worker));
    return *worker;
  }

  void deny(const MessageAdmission& admission, DomainHandle from, DomainHandle to) {
    REQUIRE(from != to);
    require_rejected(admission, from, sender(from, to), to);
  }

  void allow(const MessageAdmission& admission, DomainHandle from, DomainHandle to) {
    const auto worker = sender(from, to);
    const Message message{"route-matrix", {0, 42, 255}};
    unsigned calls = 0;
    REQUIRE(admission.deliver(from, worker, to, message, [&](const Message& value) {
      ++calls;
      REQUIRE(value.topic == message.topic);
      REQUIRE(value.body == message.body);
    }));
    REQUIRE(calls == 1);
  }
};
}

TEST_CASE("Policy messaging denies parent to child without an explicit route",
          "[message][admission][route]") {
  RouteFixture f;
  f.deny(MessageAdmission(f.tree), f.root, f.a);
}

TEST_CASE("Policy messaging denies child to ancestor without an explicit route",
          "[message][admission][route]") {
  RouteFixture f;
  f.deny(MessageAdmission(f.tree, {}), f.nested, f.root);
}

TEST_CASE("Policy messaging denies sibling delivery without an explicit route",
          "[message][admission][route]") {
  RouteFixture f;
  f.deny(MessageAdmission(f.tree), f.a, f.b);
}

TEST_CASE("Policy messaging permits explicitly configured parent child ancestor and sibling routes",
          "[message][admission][route]") {
  RouteFixture f;
  const MessageAdmission admission(f.tree, {{f.root, f.a}, {f.a, f.root},
      {f.a, f.b}, {f.b, f.a}, {f.root, f.nested}, {f.nested, f.root}});
  f.allow(admission, f.root, f.a);
  f.allow(admission, f.a, f.root);
  f.allow(admission, f.a, f.b);
  f.allow(admission, f.b, f.a);
  f.allow(admission, f.root, f.nested);
  f.allow(admission, f.nested, f.root);
}

TEST_CASE("Policy messaging same domain delivery needs no explicit route",
          "[message][admission][route]") {
  DomainTree tree;
  const auto domain = tree.create_child(tree.root(), CapabilitySet::of({C::message_send}));
  REQUIRE(domain.has_value());
  require_send_allowed(tree, *domain);
}

TEST_CASE("Policy messaging a directed route does not authorize its reverse",
          "[message][admission][route]") {
  RouteFixture f;
  const MessageAdmission admission(f.tree, {{f.a, f.b}});
  f.allow(admission, f.a, f.b);
  f.deny(admission, f.b, f.a);
}

TEST_CASE("Policy messaging route authority is not transitive",
          "[message][admission][route]") {
  RouteFixture f;
  const MessageAdmission admission(f.tree, {{f.a, f.root}, {f.root, f.b}});
  f.allow(admission, f.a, f.root);
  f.allow(admission, f.root, f.b);
  f.deny(admission, f.a, f.b);
}

TEST_CASE("Policy messaging a parent sender route is not inherited by a child",
          "[message][admission][route]") {
  RouteFixture f;
  const MessageAdmission admission(f.tree, {{f.a, f.b}});
  f.allow(admission, f.a, f.b);
  f.deny(admission, f.nested, f.b);
}

TEST_CASE("Policy messaging a route to a parent does not authorize its child",
          "[message][admission][route]") {
  RouteFixture f;
  const MessageAdmission admission(f.tree, {{f.b, f.a}});
  f.allow(admission, f.b, f.a);
  f.deny(admission, f.b, f.nested);
}

TEST_CASE("Policy messaging stale target routes do not transfer to replacements",
          "[message][admission][route][handles]") {
  RouteFixture f;
  const MessageAdmission admission(f.tree, {{f.a, f.b}});
  f.allow(admission, f.a, f.b);
  REQUIRE(f.tree.stop_subtree(f.b));
  const auto replacement = f.make_child(f.root);
  REQUIRE(replacement != f.b);
  f.deny(admission, f.a, replacement);
}

TEST_CASE("Policy messaging stale sender routes do not transfer to replacements",
          "[message][admission][route][handles]") {
  RouteFixture f;
  const MessageAdmission admission(f.tree, {{f.b, f.a}});
  f.allow(admission, f.b, f.a);
  REQUIRE(f.tree.stop_subtree(f.b));
  const auto replacement = f.make_child(f.root);
  REQUIRE(replacement != f.b);
  f.deny(admission, replacement, f.a);
}

TEST_CASE("Policy messaging foreign tree routes do not authorize local identities",
          "[message][admission][route][handles]") {
  RouteFixture f;
  RouteFixture foreign;
  const MessageAdmission admission(f.tree, {{foreign.a, f.b}, {f.a, foreign.b},
      {foreign.a, foreign.b}});
  f.deny(admission, f.a, f.b);
}

TEST_CASE("Policy messaging host route configuration is a snapshot not a caller-owned mutable list",
          "[message][admission][route]") {
  RouteFixture f;
  std::vector<MessageRoute> routes{{f.a, f.b}};
  const MessageAdmission admission(f.tree, routes);
  routes.clear();
  routes.push_back({f.b, f.a});
  f.allow(admission, f.a, f.b);
  f.deny(admission, f.b, f.a);
}

// Slice 07: sequential host-side revocation, with the original adapter,
// worker identities and route configuration retained across the operation.
namespace {
struct RevocationFixture {
  RouteFixture f;
  WorkerHandle a_worker = attach(f.a);
  WorkerHandle b_worker = attach(f.b);
  WorkerHandle nested_worker = attach(f.nested);
  const MessageAdmission admission{f.tree, {{f.a, f.b}, {f.b, f.a},
      {f.nested, f.b}, {f.b, f.nested}, {f.root, f.a}}};

  WorkerHandle attach(DomainHandle domain) {
    const auto worker = f.tree.attach_worker(domain);
    REQUIRE(worker.has_value());
    return *worker;
  }

  void allow(DomainHandle from, WorkerHandle worker, DomainHandle to) const {
    REQUIRE(f.tree.owns_worker(from, worker));
    REQUIRE(f.tree.is_live(to));
    unsigned calls = 0;
    REQUIRE(admission.deliver(from, worker, to, Message{"revocation", {42}},
        [&](const Message& value) {
          ++calls;
          REQUIRE(value.topic == "revocation");
          REQUIRE(value.body == std::vector<std::uint8_t>{42});
        }));
    REQUIRE(calls == 1);
  }

  void deny(DomainHandle from, WorkerHandle worker, DomainHandle to) const {
    REQUIRE(f.tree.owns_worker(from, worker));
    REQUIRE(f.tree.is_live(to));
    require_rejected(admission, from, worker, to);
  }
};
}

TEST_CASE("Policy messaging revoked sender cannot reuse an admitted worker or route",
          "[message][admission][revocation]") {
  RevocationFixture r;
  r.allow(r.f.a, r.a_worker, r.f.b);
  r.allow(r.f.a, r.a_worker, r.f.a);
  REQUIRE(r.f.tree.revoke_capability(r.f.a, C::message_send));
  // Receive authority is independent and the old adapter remains usable.
  r.allow(r.f.b, r.b_worker, r.f.a);
  r.deny(r.f.a, r.a_worker, r.f.b);
  r.deny(r.f.a, r.a_worker, r.f.a);
  r.deny(r.f.a, r.attach(r.f.a), r.f.b);
}

TEST_CASE("Policy messaging revoked receiver cannot reuse an admitted route",
          "[message][admission][revocation]") {
  RevocationFixture r;
  r.allow(r.f.b, r.b_worker, r.f.a);
  REQUIRE(r.f.tree.revoke_capability(r.f.a, C::message_receive));
  r.allow(r.f.a, r.a_worker, r.f.b);
  r.allow(r.f.a, r.a_worker, r.f.a);
  r.deny(r.f.b, r.b_worker, r.f.a);
}

TEST_CASE("Policy messaging sender revocation cascades to existing descendants only",
          "[message][admission][revocation]") {
  RevocationFixture r;
  const auto deep = r.f.make_child(r.f.nested);
  const auto deep_worker = r.attach(deep);
  r.allow(r.f.nested, r.nested_worker, r.f.b);
  r.allow(deep, deep_worker, deep);
  REQUIRE(r.f.tree.revoke_capability(r.f.a, C::message_send));
  r.allow(r.f.b, r.b_worker, r.f.b);
  r.allow(r.f.b, r.b_worker, r.f.nested);
  r.deny(r.f.nested, r.nested_worker, r.f.b);
  r.deny(deep, deep_worker, deep);
  REQUIRE(r.f.tree.effective_capabilities(r.f.root)->contains(C::message_send));
}

TEST_CASE("Policy messaging receiver revocation cascades to existing descendants only",
          "[message][admission][revocation]") {
  RevocationFixture r;
  r.allow(r.f.b, r.b_worker, r.f.nested);
  REQUIRE(r.f.tree.revoke_capability(r.f.a, C::message_receive));
  r.allow(r.f.nested, r.nested_worker, r.f.b);
  r.deny(r.f.b, r.b_worker, r.f.nested);
  REQUIRE(r.f.tree.effective_capabilities(r.f.root)->contains(C::message_receive));
}

TEST_CASE("Policy messaging revocation removes delegation authority and preserves unrelated rights",
          "[message][admission][revocation]") {
  DomainTree tree;
  const auto initial = CapabilitySet::of({C::create_domain, C::message_send,
      C::message_receive, C::process_spawn, C::network_egress});
  const auto parent = tree.create_child(tree.root(), initial);
  REQUIRE(parent.has_value());
  const auto child = tree.create_child(*parent);
  REQUIRE(child.has_value());
  const auto restricted = tree.create_child(*parent, CapabilitySet::of({C::create_domain}));
  REQUIRE(restricted.has_value());
  REQUIRE(tree.revoke_capability(*parent, C::message_send));
  REQUIRE(tree.revoke_capability(*parent, C::message_receive));
  REQUIRE_FALSE(tree.create_child(*parent, CapabilitySet::of({C::message_send})).has_value());
  REQUIRE_FALSE(tree.create_child(*child, CapabilitySet::of({C::message_receive})).has_value());
  const auto expected = CapabilitySet::of({C::create_domain, C::process_spawn, C::network_egress});
  REQUIRE(tree.effective_capabilities(*parent) == expected);
  REQUIRE(tree.effective_capabilities(*child) == expected);
  REQUIRE(tree.effective_capabilities(*restricted) == CapabilitySet::of({C::create_domain}));
  const auto fresh = tree.create_child(*child);
  REQUIRE(fresh.has_value());
  REQUIRE(tree.effective_capabilities(*fresh) == expected);
  const auto worker = tree.attach_worker(*fresh);
  REQUIRE(worker.has_value());
  REQUIRE(tree.can_spawn_process(*fresh, *worker));
  require_rejected(MessageAdmission(tree), *fresh, *worker, *fresh);
}

TEST_CASE("Policy messaging root revocation has no privileged bypass",
          "[message][admission][revocation]") {
  RevocationFixture r;
  const auto root_worker = r.attach(r.f.root);
  r.allow(r.f.root, root_worker, r.f.a);
  r.allow(r.f.b, r.b_worker, r.f.a);
  REQUIRE(r.f.tree.revoke_capability(r.f.root, C::message_send));
  r.deny(r.f.root, root_worker, r.f.a);
  r.deny(r.f.b, r.b_worker, r.f.a);
  r.deny(r.f.nested, r.nested_worker, r.f.nested);
  const auto fresh = r.f.make_child(r.f.root);
  r.deny(fresh, r.attach(fresh), fresh);
}

TEST_CASE("Policy messaging revocation is idempotent and does not restore authority",
          "[message][admission][revocation]") {
  RevocationFixture r;
  r.allow(r.f.a, r.a_worker, r.f.b);
  REQUIRE(r.f.tree.revoke_capability(r.f.a, C::message_send));
  REQUIRE(r.f.tree.revoke_capability(r.f.a, C::message_send));
  r.deny(r.f.a, r.a_worker, r.f.b);
  const auto empty = r.f.tree.create_child(r.f.root, CapabilitySet::of({}));
  REQUIRE(empty.has_value());
  REQUIRE(r.f.tree.revoke_capability(*empty, C::message_send));
  REQUIRE(r.f.tree.effective_capabilities(*empty) == CapabilitySet::of({}));
}

TEST_CASE("Policy messaging revocation rejects foreign stopped and stale handles without affecting live rights",
          "[message][admission][revocation][handles]") {
  RevocationFixture r;
  DomainTree foreign;
  REQUIRE_FALSE(r.f.tree.revoke_capability(foreign.root(), C::message_send));
  const auto old = r.f.make_child(r.f.root);
  REQUIRE(r.f.tree.stop_subtree(old));
  REQUIRE_FALSE(r.f.tree.revoke_capability(old, C::message_send));
  const auto replacement = r.f.make_child(r.f.root);
  REQUIRE(replacement != old);
  REQUIRE_FALSE(r.f.tree.revoke_capability(old, C::message_send));
  r.allow(replacement, r.attach(replacement), replacement);
  r.allow(r.f.a, r.a_worker, r.f.b);
  require_send_allowed(foreign, foreign.root());
}

TEST_CASE("Policy messaging revocation rejects unknown capability values without changing rights",
          "[message][admission][revocation]") {
  RevocationFixture r;
  const auto before = r.f.tree.effective_capabilities(r.f.a);
  REQUIRE(before.has_value());
  REQUIRE_FALSE(r.f.tree.revoke_capability(r.f.a, static_cast<C>(255)));
  REQUIRE(r.f.tree.effective_capabilities(r.f.a) == before);
  r.allow(r.f.a, r.a_worker, r.f.b);
}

TEST_CASE("Policy messaging unrelated capability revocation leaves messaging authority intact",
          "[message][admission][revocation]") {
  RevocationFixture r;
  REQUIRE(r.f.tree.can_spawn_process(r.f.a, r.a_worker));
  REQUIRE(r.f.tree.can_spawn_process(r.f.nested, r.nested_worker));
  REQUIRE(r.f.tree.revoke_capability(r.f.a, C::process_spawn));
  r.allow(r.f.a, r.a_worker, r.f.b);
  r.allow(r.f.b, r.b_worker, r.f.a);
  REQUIRE_FALSE(r.f.tree.can_spawn_process(r.f.a, r.a_worker));
  REQUIRE_FALSE(r.f.tree.can_spawn_process(r.f.nested, r.nested_worker));
  REQUIRE(r.f.tree.can_spawn_process(r.f.b, r.b_worker));
}

TEST_CASE("Policy messaging revocation does not contaminate a new domain generation",
          "[message][admission][revocation][handles]") {
  RevocationFixture r;
  r.allow(r.f.a, r.a_worker, r.f.b);
  REQUIRE(r.f.tree.revoke_capability(r.f.a, C::message_send));
  r.deny(r.f.a, r.a_worker, r.f.b);
  REQUIRE(r.f.tree.stop_subtree(r.f.a));
  const auto replacement = r.f.make_child(r.f.root);
  REQUIRE(replacement != r.f.a);
  const auto worker = r.attach(replacement);
  r.allow(replacement, worker, replacement);
  r.deny(replacement, worker, r.f.b);
  require_rejected(r.admission, r.f.a, r.a_worker, r.f.b);
}


// Slice 08: revocation/teardown must drain an already running synchronous
// callback before returning, across every adapter bound to the same tree.
namespace {
using namespace std::chrono_literals;

// Declared after the futures: also releases a blocked callback if a test
// assertion or async launch throws, before the futures join on destruction.
struct ReleaseCallback {
  std::promise<void>& signal;
  bool opened = false;
  void open() {
    if (!opened) {
      signal.set_value();
      opened = true;
    }
  }
  ~ReleaseCallback() { open(); }
};

struct InvalidationResult {
  bool accepted;
  bool callback_leaving;
};

void require_serialized_invalidation(DomainTree& tree, DomainHandle sender,
                                     WorkerHandle worker, DomainHandle target,
                                     const std::function<bool()>& invalidate) {
  const MessageAdmission first(tree, {{sender, target}});
  const MessageAdmission second(tree, {{sender, target}});
  const Message message{"concurrent", {7}};
  std::promise<void> entered, release, invalidation_started;
  auto entered_signal = entered.get_future();
  auto release_signal = release.get_future();
  auto started_signal = invalidation_started.get_future();
  std::atomic<bool> callback_leaving{false};
  std::future<bool> delivery;
  std::future<InvalidationResult> invalidation;
  ReleaseCallback gate{release};

  delivery = std::async(std::launch::async, [&] {
    return first.deliver(sender, worker, target, message, [&](const Message&) {
      entered.set_value();
      release_signal.wait();
      callback_leaving.store(true);
    });
  });
  REQUIRE(entered_signal.wait_for(3s) == std::future_status::ready);
  invalidation = std::async(std::launch::async, [&] {
    invalidation_started.set_value();
    const bool accepted = invalidate();
    return InvalidationResult{accepted, callback_leaving.load()};
  });
  REQUIRE(started_signal.wait_for(3s) == std::future_status::ready);
  // No sleep-based ordering. The signals establish callback entry and
  // invalidator launch; this bounded observation detects premature return.
  const bool completed_while_callback_active =
      invalidation.wait_for(300ms) == std::future_status::ready;
  gate.open();
  const bool delivered = delivery.get();
  const auto result = invalidation.get();

  // All worker threads have joined before any final assertion.
  REQUIRE(delivered);
  REQUIRE(result.accepted);
  require_rejected(first, sender, worker, target);
  require_rejected(second, sender, worker, target);
  REQUIRE_FALSE(completed_while_callback_active);
  REQUIRE(result.callback_leaving);
}
}

TEST_CASE("Policy messaging concurrent ancestor sender revocation drains active delivery",
          "[message][admission][concurrency]") {
  RevocationFixture r;
  require_serialized_invalidation(r.f.tree, r.f.nested, r.nested_worker, r.f.b,
      [&] { return r.f.tree.revoke_capability(r.f.a, C::message_send); });
}

TEST_CASE("Policy messaging concurrent ancestor receiver revocation drains active delivery",
          "[message][admission][concurrency]") {
  RevocationFixture r;
  require_serialized_invalidation(r.f.tree, r.f.b, r.b_worker, r.f.nested,
      [&] { return r.f.tree.revoke_capability(r.f.a, C::message_receive); });
}

TEST_CASE("Policy messaging concurrent sender teardown drains active delivery",
          "[message][admission][concurrency]") {
  RevocationFixture r;
  require_serialized_invalidation(r.f.tree, r.f.nested, r.nested_worker, r.f.b,
      [&] { return r.f.tree.stop_subtree(r.f.a); });
}

TEST_CASE("Policy messaging concurrent target teardown drains active delivery",
          "[message][admission][concurrency]") {
  RevocationFixture r;
  require_serialized_invalidation(r.f.tree, r.f.b, r.b_worker, r.f.nested,
      [&] { return r.f.tree.stop_subtree(r.f.a); });
}

TEST_CASE("Policy messaging concurrent same-domain revocation drains active delivery",
          "[message][admission][concurrency]") {
  RevocationFixture r;
  require_serialized_invalidation(r.f.tree, r.f.nested, r.nested_worker, r.f.nested,
      [&] { return r.f.tree.revoke_capability(r.f.nested, C::message_send); });
}

TEST_CASE("Policy messaging reentrant same-tree revocation is refused without mutation",
          "[message][admission][concurrency][reentrancy]") {
  RevocationFixture r;
  bool revoked = true;
  REQUIRE(r.admission.deliver(r.f.a, r.a_worker, r.f.b, Message{"reentrant", {}},
      [&](const Message&) {
        revoked = r.f.tree.revoke_capability(r.f.a, C::message_send);
      }));
  REQUIRE_FALSE(revoked);
  r.allow(r.f.a, r.a_worker, r.f.b);
  REQUIRE(r.f.tree.revoke_capability(r.f.a, C::message_send));
  r.deny(r.f.a, r.a_worker, r.f.b);
}

TEST_CASE("Policy messaging reentrant same-tree teardown is refused without mutation",
          "[message][admission][concurrency][reentrancy]") {
  RevocationFixture r;
  bool stopped = true;
  REQUIRE(r.admission.deliver(r.f.a, r.a_worker, r.f.b, Message{"reentrant", {}},
      [&](const Message&) { stopped = r.f.tree.stop_subtree(r.f.b); }));
  REQUIRE_FALSE(stopped);
  r.allow(r.f.a, r.a_worker, r.f.b);
  REQUIRE(r.f.tree.stop_subtree(r.f.b));
  require_rejected(r.admission, r.f.a, r.a_worker, r.f.b);
}

TEST_CASE("Policy messaging callback can inspect its tree and synchronously deliver through another adapter",
          "[message][admission][concurrency][reentrancy]") {
  RevocationFixture r;
  const MessageAdmission other(r.f.tree, {{r.f.b, r.f.a}});
  bool owned = false, target_live = false, nested_delivered = false;
  unsigned nested_calls = 0;
  REQUIRE(r.admission.deliver(r.f.a, r.a_worker, r.f.b, Message{"outer", {}},
      [&](const Message&) {
        owned = r.f.tree.owns_worker(r.f.a, r.a_worker);
        target_live = r.f.tree.is_live(r.f.b);
        nested_delivered = other.deliver(r.f.b, r.b_worker, r.f.a, Message{"nested", {}},
            [&](const Message&) { ++nested_calls; });
      }));
  REQUIRE(owned);
  REQUIRE(target_live);
  REQUIRE(nested_delivered);
  REQUIRE(nested_calls == 1);
}

TEST_CASE("Policy messaging callback exception releases serialization for subsequent invalidation",
          "[message][admission][concurrency][callback]") {
  RevocationFixture r;
  bool propagated = false;
  try {
    (void)r.admission.deliver(r.f.a, r.a_worker, r.f.b, Message{"throwing", {}},
        [](const Message&) { throw std::runtime_error("slice08 callback"); });
  } catch (const std::runtime_error& error) {
    propagated = std::string(error.what()) == "slice08 callback";
  }
  REQUIRE(propagated);
  REQUIRE(r.f.tree.revoke_capability(r.f.a, C::message_send));
  r.deny(r.f.a, r.a_worker, r.f.b);
  REQUIRE(r.f.tree.stop_subtree(r.f.b));
}

TEST_CASE("Policy messaging nested callback unwind does not release the outer invalidation barrier",
          "[message][admission][concurrency][reentrancy]") {
  RevocationFixture r;
  const MessageAdmission other(r.f.tree, {{r.f.b, r.f.a}});
  bool nested_delivered = false, nested_threw = false, revoked = true;
  REQUIRE(r.admission.deliver(r.f.a, r.a_worker, r.f.b, Message{"outer", {}},
      [&](const Message&) {
        nested_delivered = other.deliver(r.f.b, r.b_worker, r.f.a, Message{"nested", {}},
            [](const Message&) {});
        try {
          (void)other.deliver(r.f.b, r.b_worker, r.f.a, Message{"nested-throw", {}},
              [](const Message&) { throw std::runtime_error("nested callback"); });
        } catch (const std::runtime_error& error) {
          nested_threw = std::string(error.what()) == "nested callback";
        }
        revoked = r.f.tree.revoke_capability(r.f.a, C::message_send);
      }));
  REQUIRE(nested_delivered);
  REQUIRE(nested_threw);
  REQUIRE_FALSE(revoked);
  r.allow(r.f.a, r.a_worker, r.f.b);
  REQUIRE(r.f.tree.revoke_capability(r.f.a, C::message_send));
  r.deny(r.f.a, r.a_worker, r.f.b);
}

// Slice 09: a trusted broker must not substitute its own authority for the
// original requester's. All three directed policy legs must be admissible.
namespace {
struct BrokerFixture {
  DomainTree tree;
  DomainHandle requester;
  DomainHandle broker;
  DomainHandle target;
  WorkerHandle requester_worker;
  WorkerHandle broker_worker;

  static CapabilitySet both() {
    return CapabilitySet::of({C::message_send, C::message_receive});
  }
  explicit BrokerFixture(CapabilitySet requester_grant = both(),
                         CapabilitySet broker_grant = both())
      : requester(child(requester_grant)), broker(child(broker_grant)),
        target(child(both())), requester_worker(attach(requester)),
        broker_worker(attach(broker)) {}
  DomainHandle child(CapabilitySet grant) {
    const auto value = tree.create_child(tree.root(), grant);
    REQUIRE(value.has_value());
    return *value;
  }
  WorkerHandle attach(DomainHandle domain) {
    const auto value = tree.attach_worker(domain);
    REQUIRE(value.has_value());
    return *value;
  }
  std::vector<MessageRoute> routes() const {
    return {{requester, broker}, {requester, target}, {broker, target}};
  }
  void deny(const MessageAdmission& adapter, DomainHandle origin,
            WorkerHandle origin_worker) const {
    unsigned calls = 0;
    const bool accepted = adapter.deliver_on_behalf_of(origin, origin_worker,
        broker, broker_worker, target, Message{"broker-denied", {42}},
        [&](const Message&) { ++calls; });
    REQUIRE(calls == 0);
    REQUIRE_FALSE(accepted);
  }
  void deny(const MessageAdmission& adapter) const {
    deny(adapter, requester, requester_worker);
  }
  void allow(const MessageAdmission& adapter) const {
    unsigned calls = 0;
    const Message message{std::string("broker\0topic", 12), {0, 42, 255}};
    REQUIRE(adapter.deliver_on_behalf_of(requester, requester_worker,
        broker, broker_worker, target, message, [&](const Message& value) {
          ++calls;
          REQUIRE(value.topic == message.topic);
          REQUIRE(value.body == message.body);
        }));
    REQUIRE(calls == 1);
  }
  void require_broker_can_send(const MessageAdmission& adapter) const {
    unsigned calls = 0;
    REQUIRE(adapter.deliver(broker, broker_worker, target, Message{"direct", {}},
        [&](const Message&) { ++calls; }));
    REQUIRE(calls == 1);
  }
};
}

TEST_CASE("Policy messaging broker forwards only an authorized request with exact payload",
          "[message][admission][broker]") {
  BrokerFixture f;
  const MessageAdmission adapter(f.tree, f.routes());
  f.allow(adapter);
}

TEST_CASE("Policy messaging broker cannot lend send authority to a receive-only requester",
          "[message][admission][broker]") {
  BrokerFixture f(CapabilitySet::of({C::message_receive}));
  const MessageAdmission adapter(f.tree, f.routes());
  f.require_broker_can_send(adapter);
  f.deny(adapter);
}

TEST_CASE("Policy messaging broker cannot lend its route to a requester missing a target route",
          "[message][admission][broker]") {
  BrokerFixture f;
  const MessageAdmission adapter(f.tree, {{f.requester, f.broker}, {f.broker, f.target}});
  f.require_broker_can_send(adapter);
  f.deny(adapter);
}

TEST_CASE("Policy messaging broker must be an authorized receiver of the original request",
          "[message][admission][broker]") {
  BrokerFixture f(BrokerFixture::both(), CapabilitySet::of({C::message_send}));
  const MessageAdmission adapter(f.tree, f.routes());
  f.require_broker_can_send(adapter);
  f.deny(adapter);
}

TEST_CASE("Policy messaging broker requires an explicit requester to broker route",
          "[message][admission][broker]") {
  BrokerFixture f;
  const MessageAdmission adapter(f.tree, {{f.requester, f.target}, {f.broker, f.target}});
  f.require_broker_can_send(adapter);
  f.deny(adapter);
}

TEST_CASE("Policy messaging broker refuses an impersonated requester",
          "[message][admission][broker]") {
  BrokerFixture f;
  const MessageAdmission adapter(f.tree, f.routes());
  f.require_broker_can_send(adapter);
  f.deny(adapter, f.requester, f.broker_worker);
}

TEST_CASE("Policy messaging broker refuses foreign requester identities",
          "[message][admission][broker]") {
  BrokerFixture f;
  DomainTree foreign;
  const auto worker = foreign.attach_worker(foreign.root());
  REQUIRE(worker.has_value());
  auto routes = f.routes();
  routes.push_back({foreign.root(), f.broker});
  routes.push_back({foreign.root(), f.target});
  const MessageAdmission adapter(f.tree, routes);
  f.require_broker_can_send(adapter);
  f.deny(adapter, foreign.root(), *worker);
}

TEST_CASE("Policy messaging broker rejects a stale requester after slot reuse",
          "[message][admission][broker]") {
  BrokerFixture f;
  auto routes = f.routes();
  REQUIRE(f.tree.stop_subtree(f.requester));
  const auto replacement = f.child(BrokerFixture::both());
  const auto worker = f.attach(replacement);
  REQUIRE(replacement != f.requester);
  REQUIRE(worker != f.requester_worker);
  routes.push_back({replacement, f.broker});
  routes.push_back({replacement, f.target});
  const MessageAdmission adapter(f.tree, routes);
  f.require_broker_can_send(adapter);
  f.deny(adapter);
  f.deny(adapter, replacement, f.requester_worker);
}

TEST_CASE("Policy messaging broker cannot restore a revoked requester send grant",
          "[message][admission][broker]") {
  BrokerFixture f;
  const MessageAdmission adapter(f.tree, f.routes());
  f.allow(adapter);
  REQUIRE(f.tree.revoke_capability(f.requester, C::message_send));
  f.require_broker_can_send(adapter);
  f.deny(adapter);
}

TEST_CASE("Policy messaging requester authority cannot replace a missing broker send grant",
          "[message][admission][broker]") {
  BrokerFixture f(BrokerFixture::both(), CapabilitySet::of({C::message_receive}));
  const MessageAdmission adapter(f.tree, f.routes());
  f.deny(adapter);
}

TEST_CASE("Policy messaging requester authority cannot replace a missing broker target route",
          "[message][admission][broker]") {
  BrokerFixture f;
  const MessageAdmission adapter(f.tree, {{f.requester, f.broker}, {f.requester, f.target}});
  f.deny(adapter);
}

TEST_CASE("Policy messaging broker rejects an impersonated broker even for an authorized requester",
          "[message][admission][broker]") {
  BrokerFixture f;
  const MessageAdmission adapter(f.tree, f.routes());
  unsigned calls = 0;
  REQUIRE_FALSE(adapter.deliver_on_behalf_of(f.requester, f.requester_worker,
      f.broker, f.requester_worker, f.target, Message{"bad-broker", {}},
      [&](const Message&) { ++calls; }));
  REQUIRE(calls == 0);
}

TEST_CASE("Policy messaging broker preserves callback exception and empty callback semantics",
          "[message][admission][broker]") {
  BrokerFixture f;
  const MessageAdmission adapter(f.tree, f.routes());
  REQUIRE_FALSE(adapter.deliver_on_behalf_of(f.requester, f.requester_worker,
      f.broker, f.broker_worker, f.target, Message{"empty", {}}, {}));
  unsigned calls = 0;
  bool propagated = false;
  try {
    (void)adapter.deliver_on_behalf_of(f.requester, f.requester_worker,
        f.broker, f.broker_worker, f.target, Message{"throw", {}},
        [&](const Message&) { ++calls; throw std::runtime_error("broker callback"); });
  } catch (const std::runtime_error& error) {
    propagated = std::string(error.what()) == "broker callback";
  }
  REQUIRE(propagated);
  REQUIRE(calls == 1);
  f.allow(adapter);
}

// Slice 10: private queued snapshots retain original identity and route;
// authorization is checked again when the item is removed for dispatch.
namespace {
using Workers::runtime::MessageAdmissionQueue;
using Workers::runtime::QueuedMessageMetadata;
using Workers::runtime::QueueDispatchResult;
using QResult = QueueDispatchResult;

void require_queue_denied(MessageAdmissionQueue& queue) {
  unsigned calls = 0;
  const auto result = queue.try_dispatch([&](const QueuedMessageMetadata&, const Message&) { ++calls; });
  REQUIRE(calls == 0);
  REQUIRE(result == QResult::rejected);
  REQUIRE(queue.try_dispatch([](const QueuedMessageMetadata&, const Message&) {}) == QResult::empty);
}
}

TEST_CASE("Policy queue snapshots original identities directed route and binary payload in FIFO order", "[message][queue]") {
  BrokerFixture f;
  auto routes = f.routes();
  MessageAdmissionQueue queue(f.tree, routes);
  routes.clear();
  Message msg{std::string("q\0x", 3), {0, 255, 42}};
  REQUIRE(queue.enqueue(f.requester, f.requester_worker, f.target, msg));
  msg.topic = "changed";
  msg.body[0] = 99;
  REQUIRE(queue.enqueue(f.broker, f.broker_worker, f.target, msg));
  unsigned calls = 0;
  REQUIRE(queue.try_dispatch([&](const QueuedMessageMetadata& meta, const Message& value) {
    ++calls;
    REQUIRE(meta.sender.domain == f.requester);
    REQUIRE(meta.sender.worker == f.requester_worker);
    REQUIRE(meta.target == f.target);
    REQUIRE_FALSE(meta.broker.has_value());
    REQUIRE(value.topic == std::string("q\0x", 3));
    REQUIRE(value.body == std::vector<std::uint8_t>{0, 255, 42});
  }) == QResult::delivered);
  REQUIRE(queue.try_dispatch([&](const QueuedMessageMetadata& meta, const Message& value) {
    ++calls;
    REQUIRE(meta.sender.domain == f.broker);
    REQUIRE(meta.sender.worker == f.broker_worker);
    REQUIRE(meta.target == f.target);
    REQUIRE_FALSE(meta.broker.has_value());
    REQUIRE(value.topic == "changed");
    REQUIRE(value.body == msg.body);
  }) == QResult::delivered);
  REQUIRE(calls == 2);
  REQUIRE(queue.try_dispatch([](const QueuedMessageMetadata&, const Message&) {}) == QResult::empty);
}

TEST_CASE("Policy queue denies unauthorized enqueue without leaving work", "[message][queue]") {
  BrokerFixture f;
  MessageAdmissionQueue queue(f.tree, {{f.requester, f.target}});
  REQUIRE_FALSE(queue.enqueue(f.broker, f.requester_worker, f.target, Message{"spoof", {}}));
  REQUIRE_FALSE(queue.enqueue(f.broker, f.broker_worker, f.target, Message{"no route", {}}));
  DomainTree foreign;
  REQUIRE_FALSE(queue.enqueue(f.requester, f.requester_worker, foreign.root(), Message{"foreign", {}}));
  REQUIRE_FALSE(queue.enqueue_on_behalf_of(f.requester, f.requester_worker, f.broker, f.broker_worker, f.target, Message{"no broker route", {}}));
  REQUIRE(queue.try_dispatch([](const QueuedMessageMetadata&, const Message&) {}) == QResult::empty);
}

TEST_CASE("Policy queue preserves original requester and broker metadata", "[message][queue][broker]") {
  BrokerFixture f;
  MessageAdmissionQueue queue(f.tree, f.routes());
  REQUIRE(queue.enqueue_on_behalf_of(f.requester, f.requester_worker, f.broker, f.broker_worker, f.target, Message{"brokered", {7}}));
  unsigned calls = 0;
  REQUIRE(queue.try_dispatch([&](const QueuedMessageMetadata& meta, const Message& msg) {
    ++calls;
    REQUIRE(meta.sender.domain == f.requester);
    REQUIRE(meta.sender.worker == f.requester_worker);
    REQUIRE(meta.broker.has_value());
    REQUIRE(meta.broker->domain == f.broker);
    REQUIRE(meta.broker->worker == f.broker_worker);
    REQUIRE(meta.target == f.target);
    REQUIRE(msg.topic == "brokered");
    REQUIRE(msg.body == std::vector<std::uint8_t>{7});
  }) == QResult::delivered);
  REQUIRE(calls == 1);
}

TEST_CASE("Policy queue rechecks revoked sender authority at dispatch", "[message][queue][revocation]") {
  BrokerFixture f;
  MessageAdmissionQueue queue(f.tree, f.routes());
  REQUIRE(queue.enqueue(f.requester, f.requester_worker, f.target, Message{"queued", {}}));
  REQUIRE(f.tree.revoke_capability(f.requester, C::message_send));
  require_queue_denied(queue);
}

TEST_CASE("Policy queue rechecks revoked receiver authority at dispatch", "[message][queue][revocation]") {
  BrokerFixture f;
  MessageAdmissionQueue queue(f.tree, f.routes());
  REQUIRE(queue.enqueue(f.requester, f.requester_worker, f.target, Message{"queued", {}}));
  REQUIRE(f.tree.revoke_capability(f.target, C::message_receive));
  require_queue_denied(queue);
}

TEST_CASE("Policy queue rejects stale sender after domain and worker replacement", "[message][queue][handles]") {
  BrokerFixture f;
  MessageAdmissionQueue queue(f.tree, f.routes());
  REQUIRE(queue.enqueue(f.requester, f.requester_worker, f.target, Message{"queued", {}}));
  REQUIRE(f.tree.stop_subtree(f.requester));
  const auto replacement = f.child(BrokerFixture::both());
  const auto worker = f.attach(replacement);
  REQUIRE(replacement != f.requester);
  REQUIRE(worker != f.requester_worker);
  require_queue_denied(queue);
}

TEST_CASE("Policy queue rejects stale target after domain replacement", "[message][queue][handles]") {
  BrokerFixture f;
  MessageAdmissionQueue queue(f.tree, f.routes());
  REQUIRE(queue.enqueue(f.requester, f.requester_worker, f.target, Message{"queued", {}}));
  REQUIRE(f.tree.stop_subtree(f.target));
  REQUIRE(f.child(BrokerFixture::both()) != f.target);
  require_queue_denied(queue);
}

TEST_CASE("Policy queue rechecks original requester after brokered enqueue", "[message][queue][broker]") {
  BrokerFixture f;
  MessageAdmissionQueue queue(f.tree, f.routes());
  REQUIRE(queue.enqueue_on_behalf_of(f.requester, f.requester_worker, f.broker, f.broker_worker, f.target, Message{"queued", {}}));
  REQUIRE(f.tree.revoke_capability(f.requester, C::message_send));
  require_queue_denied(queue);
}

TEST_CASE("Policy queue rechecks broker receive authority after enqueue", "[message][queue][broker]") {
  BrokerFixture f;
  MessageAdmissionQueue queue(f.tree, f.routes());
  REQUIRE(queue.enqueue_on_behalf_of(f.requester, f.requester_worker, f.broker, f.broker_worker, f.target, Message{"queued", {}}));
  REQUIRE(f.tree.revoke_capability(f.broker, C::message_receive));
  require_queue_denied(queue);
}

TEST_CASE("Policy queue rechecks broker send authority after enqueue", "[message][queue][broker]") {
  BrokerFixture f;
  MessageAdmissionQueue queue(f.tree, f.routes());
  REQUIRE(queue.enqueue_on_behalf_of(f.requester, f.requester_worker, f.broker, f.broker_worker, f.target, Message{"queued", {}}));
  REQUIRE(f.tree.revoke_capability(f.broker, C::message_send));
  require_queue_denied(queue);
}

TEST_CASE("Policy queue rejects stale broker after replacement", "[message][queue][broker]") {
  BrokerFixture f;
  MessageAdmissionQueue queue(f.tree, f.routes());
  REQUIRE(queue.enqueue_on_behalf_of(f.requester, f.requester_worker, f.broker, f.broker_worker, f.target, Message{"queued", {}}));
  REQUIRE(f.tree.stop_subtree(f.broker));
  const auto replacement = f.child(BrokerFixture::both());
  REQUIRE(replacement != f.broker);
  REQUIRE(f.attach(replacement) != f.broker_worker);
  require_queue_denied(queue);
}

TEST_CASE("Policy queue rejection consumes only the denied item", "[message][queue]") {
  BrokerFixture f;
  MessageAdmissionQueue queue(f.tree, f.routes());
  REQUIRE(queue.enqueue(f.requester, f.requester_worker, f.target, Message{"denied", {}}));
  REQUIRE(queue.enqueue(f.broker, f.broker_worker, f.target, Message{"allowed", {}}));
  REQUIRE(f.tree.revoke_capability(f.requester, C::message_send));
  unsigned calls = 0;
  REQUIRE(queue.try_dispatch([&](const QueuedMessageMetadata&, const Message&) { ++calls; }) == QResult::rejected);
  REQUIRE(calls == 0);
  REQUIRE(queue.try_dispatch([&](const QueuedMessageMetadata& meta, const Message& msg) {
    ++calls;
    REQUIRE(meta.sender.domain == f.broker);
    REQUIRE(msg.topic == "allowed");
  }) == QResult::delivered);
  REQUIRE(calls == 1);
}

TEST_CASE("Policy queue preserves same-domain send-only admission", "[message][queue]") {
  BrokerFixture f(CapabilitySet::of({C::message_send}));
  MessageAdmissionQueue queue(f.tree);
  REQUIRE(queue.enqueue(f.requester, f.requester_worker, f.requester, Message{"local", {}}));
  REQUIRE(queue.try_dispatch([&](const QueuedMessageMetadata& meta, const Message&) {
    REQUIRE(meta.sender.domain == meta.target);
    REQUIRE(meta.sender.domain == f.requester);
  }) == QResult::delivered);
}

TEST_CASE("Policy queue empty callback retains item and thrown callback consumes it", "[message][queue][callback]") {
  BrokerFixture f;
  MessageAdmissionQueue queue(f.tree, f.routes());
  REQUIRE(queue.enqueue(f.requester, f.requester_worker, f.target, Message{"queued", {}}));
  REQUIRE(queue.try_dispatch({}) == QResult::invalid_callback);
  unsigned calls = 0;
  bool threw = false;
  try {
    (void)queue.try_dispatch([&](const QueuedMessageMetadata&, const Message&) {
      ++calls;
      throw std::runtime_error("queue callback");
    });
  } catch (const std::runtime_error& ex) {
    threw = std::string(ex.what()) == "queue callback";
  }
  REQUIRE(threw);
  REQUIRE(calls == 1);
  REQUIRE(queue.try_dispatch([](const QueuedMessageMetadata&, const Message&) {}) == QResult::empty);
  REQUIRE(f.tree.revoke_capability(f.requester, C::message_send));
}

TEST_CASE("Policy queue shares callback invalidation barrier and supports nested dispatch", "[message][queue][callback]") {
  BrokerFixture f;
  MessageAdmissionQueue queue(f.tree, f.routes());
  REQUIRE(queue.enqueue(f.requester, f.requester_worker, f.target, Message{"outer", {}}));
  REQUIRE(queue.enqueue(f.broker, f.broker_worker, f.target, Message{"inner", {}}));
  unsigned calls = 0;
  REQUIRE(queue.try_dispatch([&](const QueuedMessageMetadata&, const Message& msg) {
    ++calls;
    REQUIRE(msg.topic == "outer");
    REQUIRE_FALSE(f.tree.revoke_capability(f.requester, C::message_send));
    REQUIRE(queue.try_dispatch([&](const QueuedMessageMetadata&, const Message& inner) {
      ++calls;
      REQUIRE(inner.topic == "inner");
      REQUIRE_FALSE(f.tree.stop_subtree(f.target));
    }) == QResult::delivered);
    REQUIRE(msg.topic == "outer");
    REQUIRE_FALSE(f.tree.stop_subtree(f.target));
  }) == QResult::delivered);
  REQUIRE(calls == 2);
  REQUIRE(f.tree.stop_subtree(f.target));
}

// Slice 16: bounded, nonblocking admission to the trusted-host FIFO.
namespace {
using Workers::runtime::MessageQueueLimits;
const Message small_message{"q", {1}};
QResult drain_one(MessageAdmissionQueue& q) {
  return q.try_dispatch([](const QueuedMessageMetadata&, const Message&) {});
}
}
TEST_CASE("Policy queue route capacity is shared by workers but not unrelated routes", "[message][queue][bounds]") {
  BrokerFixture f;
  MessageAdmissionQueue q(f.tree, f.routes(), {4, 1, 16});
  const auto second = f.attach(f.requester);
  REQUIRE(q.enqueue(f.requester, f.requester_worker, f.target, small_message));
  REQUIRE_FALSE(q.enqueue(f.requester, second, f.target, small_message));
  REQUIRE(q.enqueue(f.broker, f.broker_worker, f.target, small_message));
  REQUIRE(drain_one(q) == QResult::delivered);
  REQUIRE(q.enqueue(f.requester, second, f.target, small_message));
  REQUIRE(drain_one(q) == QResult::delivered);
  REQUIRE(drain_one(q) == QResult::delivered);
  REQUIRE(drain_one(q) == QResult::empty);
}
TEST_CASE("Policy queue total capacity spans all routes without dropping old items", "[message][queue][bounds]") {
  BrokerFixture f;
  MessageAdmissionQueue q(f.tree, f.routes(), {2, 2, 16});
  REQUIRE(q.enqueue(f.requester, f.requester_worker, f.target, {"first", {}}));
  REQUIRE(q.enqueue(f.broker, f.broker_worker, f.target, {"second", {}}));
  REQUIRE_FALSE(q.enqueue(f.requester, f.requester_worker, f.broker, {"third", {}}));
  REQUIRE(q.try_dispatch([](const QueuedMessageMetadata&, const Message& m) { REQUIRE(m.topic == "first"); }) == QResult::delivered);
  REQUIRE(q.enqueue(f.requester, f.requester_worker, f.broker, {"third", {}}));
  REQUIRE(q.try_dispatch([](const QueuedMessageMetadata&, const Message& m) { REQUIRE(m.topic == "second"); }) == QResult::delivered);
  REQUIRE(q.try_dispatch([](const QueuedMessageMetadata&, const Message& m) { REQUIRE(m.topic == "third"); }) == QResult::delivered);
  REQUIRE(drain_one(q) == QResult::empty);
}
TEST_CASE("Policy queue same-domain delivery also consumes route capacity", "[message][queue][bounds]") {
  BrokerFixture f;
  MessageAdmissionQueue q(f.tree, {}, {4, 1, 16});
  REQUIRE(q.enqueue(f.requester, f.requester_worker, f.requester, small_message));
  REQUIRE_FALSE(q.enqueue(f.requester, f.requester_worker, f.requester, small_message));
  REQUIRE(q.enqueue(f.broker, f.broker_worker, f.broker, small_message));
}
TEST_CASE("Policy queue counts binary topic and body together before copying", "[message][queue][bounds]") {
  BrokerFixture f;
  MessageAdmissionQueue q(f.tree, f.routes(), {4, 2, 4});
  REQUIRE(q.enqueue(f.requester, f.requester_worker, f.target, {std::string("a\0", 2), {1, 2}}));
  REQUIRE_FALSE(q.enqueue(f.requester, f.requester_worker, f.target, {std::string("a\0b", 3), {1, 2}}));
  REQUIRE_FALSE(q.enqueue(f.broker, f.broker_worker, f.target, {"12345", {}}));
  REQUIRE_FALSE(q.enqueue(f.broker, f.broker_worker, f.target, {"", {1, 2, 3, 4, 5}}));
  REQUIRE(drain_one(q) == QResult::delivered);
  REQUIRE(drain_one(q) == QResult::empty);
}
TEST_CASE("Policy queue zero global capacity refuses work", "[message][queue][bounds]") {
  BrokerFixture f;
  MessageAdmissionQueue q(f.tree, f.routes(), {0, 1, 16});
  REQUIRE_FALSE(q.enqueue(f.requester, f.requester_worker, f.target, small_message));
  REQUIRE(drain_one(q) == QResult::empty);
}
TEST_CASE("Policy queue zero route capacity refuses work", "[message][queue][bounds]") {
  BrokerFixture f;
  MessageAdmissionQueue q(f.tree, f.routes(), {2, 0, 16});
  REQUIRE_FALSE(q.enqueue(f.requester, f.requester_worker, f.target, small_message));
  REQUIRE(drain_one(q) == QResult::empty);
}
TEST_CASE("Policy queue zero byte limit permits exactly empty messages", "[message][queue][bounds]") {
  BrokerFixture f;
  MessageAdmissionQueue q(f.tree, f.routes(), {2, 2, 0});
  REQUIRE(q.enqueue(f.requester, f.requester_worker, f.target, {"", {}}));
  REQUIRE_FALSE(q.enqueue(f.requester, f.requester_worker, f.target, {"", {0}}));
  REQUIRE(drain_one(q) == QResult::delivered);
  REQUIRE(drain_one(q) == QResult::empty);
}
TEST_CASE("Policy queue brokered insertion cannot bypass a full policy leg", "[message][queue][bounds]") {
  BrokerFixture f;
  for (const auto& route : f.routes()) {
    MessageAdmissionQueue q(f.tree, f.routes(), {4, 1, 16});
    const auto worker = route.sender == f.requester ? f.requester_worker : f.broker_worker;
    REQUIRE(q.enqueue(route.sender, worker, route.target, small_message));
    REQUIRE_FALSE(q.enqueue_on_behalf_of(f.requester, f.requester_worker, f.broker, f.broker_worker, f.target, small_message));
    REQUIRE(drain_one(q) == QResult::delivered);
    REQUIRE(q.enqueue_on_behalf_of(f.requester, f.requester_worker, f.broker, f.broker_worker, f.target, small_message));
    REQUIRE(drain_one(q) == QResult::delivered);
    REQUIRE(drain_one(q) == QResult::empty);
  }
}
TEST_CASE("Policy queue brokered work occupies every policy leg", "[message][queue][bounds]") {
  BrokerFixture f;
  MessageAdmissionQueue q(f.tree, f.routes(), {4, 1, 16});
  REQUIRE(q.enqueue_on_behalf_of(f.requester, f.requester_worker, f.broker, f.broker_worker, f.target, small_message));
  for (const auto& route : f.routes()) {
    const auto worker = route.sender == f.requester ? f.requester_worker : f.broker_worker;
    REQUIRE_FALSE(q.enqueue(route.sender, worker, route.target, small_message));
  }
  REQUIRE(drain_one(q) == QResult::delivered);
  REQUIRE(q.enqueue(f.broker, f.broker_worker, f.target, small_message));
}
TEST_CASE("Policy queue brokered work respects total and byte limits", "[message][queue][bounds]") {
  BrokerFixture f;
  MessageAdmissionQueue q(f.tree, f.routes(), {1, 4, 2});
  REQUIRE_FALSE(q.enqueue_on_behalf_of(f.requester, f.requester_worker, f.broker, f.broker_worker, f.target, {"abc", {}}));
  REQUIRE(q.enqueue(f.requester, f.requester_worker, f.target, small_message));
  REQUIRE_FALSE(q.enqueue_on_behalf_of(f.requester, f.requester_worker, f.broker, f.broker_worker, f.target, small_message));
  REQUIRE(drain_one(q) == QResult::delivered);
  REQUIRE(q.enqueue_on_behalf_of(f.requester, f.requester_worker, f.broker, f.broker_worker, f.target, small_message));
}
TEST_CASE("Policy queue duplicate broker legs charge one pending item", "[message][queue][bounds]") {
  BrokerFixture f;
  MessageAdmissionQueue q(f.tree, f.routes(), {1, 1, 2});
  REQUIRE(q.enqueue_on_behalf_of(f.requester, f.requester_worker, f.requester, f.requester_worker, f.target, small_message));
  REQUIRE(drain_one(q) == QResult::delivered);
}
TEST_CASE("Policy queue invalid admission and rejected dispatch do not leak capacity", "[message][queue][bounds]") {
  BrokerFixture f;
  MessageAdmissionQueue q(f.tree, f.routes(), {1, 1, 2});
  REQUIRE_FALSE(q.enqueue(f.broker, f.requester_worker, f.target, small_message));
  REQUIRE(q.enqueue(f.requester, f.requester_worker, f.target, small_message));
  REQUIRE(f.tree.revoke_capability(f.requester, C::message_send));
  REQUIRE(drain_one(q) == QResult::rejected);
  REQUIRE(q.enqueue(f.broker, f.broker_worker, f.target, small_message));
  REQUIRE(drain_one(q) == QResult::delivered);
}
TEST_CASE("Policy queue releases capacity before callback and on exception", "[message][queue][bounds]") {
  BrokerFixture f;
  MessageAdmissionQueue q(f.tree, f.routes(), {1, 1, 2});
  REQUIRE(q.enqueue(f.requester, f.requester_worker, f.target, small_message));
  bool threw = false;
  try {
    (void)q.try_dispatch([&](const QueuedMessageMetadata&, const Message&) {
      REQUIRE(q.enqueue(f.requester, f.requester_worker, f.target, small_message));
      throw std::runtime_error("bounds callback");
    });
  } catch (const std::runtime_error& e) { threw = std::string(e.what()) == "bounds callback"; }
  REQUIRE(threw);
  REQUIRE(drain_one(q) == QResult::delivered);
  REQUIRE(drain_one(q) == QResult::empty);
  REQUIRE(q.enqueue(f.requester, f.requester_worker, f.target, small_message));
}
TEST_CASE("Policy queue empty callback keeps capacity occupied", "[message][queue][bounds]") {
  BrokerFixture f;
  MessageAdmissionQueue q(f.tree, f.routes(), {1, 1, 2});
  REQUIRE(q.enqueue(f.requester, f.requester_worker, f.target, small_message));
  REQUIRE(q.try_dispatch({}) == QResult::invalid_callback);
  REQUIRE_FALSE(q.enqueue(f.requester, f.requester_worker, f.target, small_message));
  REQUIRE(drain_one(q) == QResult::delivered);
  REQUIRE(q.enqueue(f.requester, f.requester_worker, f.target, small_message));
}
TEST_CASE("Policy queue simultaneous producers cannot overbook capacity", "[message][queue][bounds]") {
  BrokerFixture f;
  MessageAdmissionQueue q(f.tree, f.routes(), {1, 1, 2});
  std::promise<void> start;
  auto go = start.get_future().share();
  auto a = std::async(std::launch::async, [&] { go.wait(); return q.enqueue(f.requester, f.requester_worker, f.target, small_message); });
  auto b = std::async(std::launch::async, [&] { go.wait(); return q.enqueue(f.requester, f.requester_worker, f.target, small_message); });
  start.set_value();
  const bool first = a.get();
  const bool second = b.get();
  REQUIRE(first != second);
  REQUIRE(drain_one(q) == QResult::delivered);
  REQUIRE(drain_one(q) == QResult::empty);
}

// Slice 06: aggregate pending payload budget, not RSS accounting.
TEST_CASE("Policy queue aggregate bytes span routes and preserve FIFO at saturation", "[message][queue][bounds][hardening]") {
  BrokerFixture f;
  MessageAdmissionQueue q(f.tree, f.routes(), {8, 8, 16, 5});
  const Message first{std::string("a\0", 2), {1}}, second{"b", {2}};
  REQUIRE(q.enqueue(f.requester, f.requester_worker, f.target, first));
  REQUIRE(q.enqueue(f.broker, f.broker_worker, f.target, second));
  REQUIRE_FALSE(q.enqueue(f.requester, f.requester_worker, f.broker, {"c", {}}));
  REQUIRE(q.try_dispatch([&](const QueuedMessageMetadata&, const Message& m) {
    REQUIRE(m.topic == first.topic); REQUIRE(m.body == first.body);
  }) == QResult::delivered);
  REQUIRE(q.enqueue(f.requester, f.requester_worker, f.broker, {"ccc", {}}));
  REQUIRE(q.try_dispatch([&](const QueuedMessageMetadata&, const Message& m) {
    REQUIRE(m.topic == second.topic); REQUIRE(m.body == second.body);
  }) == QResult::delivered);
  REQUIRE(q.try_dispatch([](const QueuedMessageMetadata&, const Message& m) { REQUIRE(m.topic == "ccc"); }) == QResult::delivered);
  REQUIRE(drain_one(q) == QResult::empty);
}
TEST_CASE("Policy queue zero aggregate bytes permits only empty payloads", "[message][queue][bounds][hardening]") {
  BrokerFixture f;
  MessageAdmissionQueue q(f.tree, f.routes(), {8, 8, 16, 0});
  REQUIRE_FALSE(q.enqueue(f.requester, f.requester_worker, f.target, {"x", {}}));
  REQUIRE_FALSE(q.enqueue(f.broker, f.broker_worker, f.target, {"", {0}}));
  REQUIRE(q.enqueue(f.requester, f.requester_worker, f.target, {}));
  REQUIRE(q.enqueue_on_behalf_of(f.requester, f.requester_worker, f.broker, f.broker_worker, f.target, {}));
  REQUIRE(drain_one(q) == QResult::delivered);
  REQUIRE(drain_one(q) == QResult::delivered);
  REQUIRE(drain_one(q) == QResult::empty);
}
TEST_CASE("Policy queue brokered payload charges aggregate bytes once across all legs", "[message][queue][bounds][hardening]") {
  BrokerFixture f;
  MessageAdmissionQueue q(f.tree, f.routes(), {8, 8, 16, 4});
  REQUIRE(q.enqueue_on_behalf_of(f.requester, f.requester_worker, f.broker, f.broker_worker, f.target, {"b", {1, 2}}));
  REQUIRE(q.enqueue(f.broker, f.broker_worker, f.target, {"x", {}}));
  REQUIRE_FALSE(q.enqueue(f.requester, f.requester_worker, f.broker, {"y", {}}));
  REQUIRE(drain_one(q) == QResult::delivered);
  REQUIRE(q.enqueue_on_behalf_of(f.requester, f.requester_worker, f.broker, f.broker_worker, f.target, {"b", {1, 2}}));
  REQUIRE_FALSE(q.enqueue(f.broker, f.broker_worker, f.target, {"z", {}}));
  REQUIRE(drain_one(q) == QResult::delivered);
  REQUIRE(drain_one(q) == QResult::delivered);
  REQUIRE(drain_one(q) == QResult::empty);
}
TEST_CASE("Policy queue rejected stale item releases its entire aggregate byte charge", "[message][queue][bounds][hardening]") {
  BrokerFixture f;
  MessageAdmissionQueue q(f.tree, f.routes(), {8, 8, 16, 2});
  REQUIRE(q.enqueue(f.requester, f.requester_worker, f.target, small_message));
  REQUIRE_FALSE(q.enqueue(f.broker, f.broker_worker, f.target, small_message));
  REQUIRE(f.tree.revoke_capability(f.requester, C::message_send));
  REQUIRE(drain_one(q) == QResult::rejected);
  REQUIRE(q.enqueue(f.broker, f.broker_worker, f.target, small_message));
  REQUIRE(drain_one(q) == QResult::delivered);
  REQUIRE(drain_one(q) == QResult::empty);
}
TEST_CASE("Policy queue invalid callback cannot free aggregate byte capacity", "[message][queue][bounds][hardening]") {
  BrokerFixture f;
  MessageAdmissionQueue q(f.tree, f.routes(), {8, 8, 16, 2});
  REQUIRE(q.enqueue(f.requester, f.requester_worker, f.target, small_message));
  REQUIRE(q.try_dispatch({}) == QResult::invalid_callback);
  REQUIRE_FALSE(q.enqueue(f.broker, f.broker_worker, f.target, small_message));
  REQUIRE(drain_one(q) == QResult::delivered);
  REQUIRE(q.enqueue(f.broker, f.broker_worker, f.target, small_message));
}
TEST_CASE("Policy queue concurrent producers cannot overbook aggregate bytes", "[message][queue][bounds][hardening]") {
  BrokerFixture f;
  MessageAdmissionQueue q(f.tree, f.routes(), {8, 8, 16, 2});
  std::promise<void> start;
  auto go = start.get_future().share();
  auto a = std::async(std::launch::async, [&] { go.wait(); return q.enqueue(f.requester, f.requester_worker, f.target, small_message); });
  auto b = std::async(std::launch::async, [&] { go.wait(); return q.enqueue(f.broker, f.broker_worker, f.target, small_message); });
  start.set_value();
  const bool first = a.get(), second = b.get();
  REQUIRE(first != second);
  REQUIRE(drain_one(q) == QResult::delivered);
  REQUIRE(drain_one(q) == QResult::empty);
  REQUIRE(q.enqueue(f.requester, f.requester_worker, f.target, small_message));
}
TEST_CASE("Policy queue releases aggregate bytes before nested enqueue and exceptional callback unwind", "[message][queue][bounds][hardening]") {
  BrokerFixture f;
  MessageAdmissionQueue q(f.tree, f.routes(), {8, 8, 16, 2});
  REQUIRE(q.enqueue(f.requester, f.requester_worker, f.target, small_message));
  bool threw = false;
  try {
    (void)q.try_dispatch([&](const QueuedMessageMetadata&, const Message&) {
      REQUIRE(q.enqueue(f.broker, f.broker_worker, f.target, small_message));
      throw std::runtime_error("aggregate bytes");
    });
  } catch (const std::runtime_error& e) { threw = std::string(e.what()) == "aggregate bytes"; }
  REQUIRE(threw);
  REQUIRE(drain_one(q) == QResult::delivered);
  REQUIRE(drain_one(q) == QResult::empty);
  REQUIRE(q.enqueue(f.requester, f.requester_worker, f.target, small_message));
}
