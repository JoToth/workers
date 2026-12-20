#pragma once

#include <Workers/export.hpp>
#include <Workers/queue/message.hpp>
#include <Workers/runtime/domain_tree.hpp>

#include <cstddef>
#include <deque>
#include <functional>
#include <optional>
#include <vector>

namespace Workers::runtime {

// An exact, directed route between generation-aware domain identities.
// Route configuration is supplied by the trusted host, not a message sender.
struct MessageRoute {
  DomainHandle sender;
  DomainHandle target;
};

// v0.8.0-dev Slices 01–09: host-side identity, sender/receiver capability, route and callback contract.
// This adapter is NOT peer authentication or transport authorization.
class WORKERS_API MessageAdmission final {
 public:
  explicit MessageAdmission(const DomainTree& tree) noexcept;
  // Owns a snapshot of the host-supplied route list. The one-argument
  // constructor represents an empty list (no cross-domain delivery).
  MessageAdmission(const DomainTree& tree, std::vector<MessageRoute> routes);

  // Returns false without invoking the callback when the claimed sender
  // domain does not own the live worker, lacks message_send, the target
  // is not live in this tree, a cross-domain target lacks message_receive,
  // no exact directed cross-domain route is configured, or the callback is
  // empty. Same-domain delivery needs no receive grant or route.
  // Returns true only after the callback completes normally. An invoked callback receives the
  // original message and its exceptions propagate unchanged, without retry
  // or rollback.
  // All delivery and invalidation on a tree are serialized through a shared
  // recursive gate, including across adapters. Same-thread nested delivery
  // and tree queries are supported. Same-thread same-tree invalidation from
  // a callback is refused. Callbacks must not wait for another thread to
  // deliver or invalidate on the same tree, or form cyclic lock dependencies.
  // No fairness, latency bound, or asynchronous completion guarantee.
  [[nodiscard]] bool deliver(DomainHandle claimed_sender_domain,
                             WorkerHandle sender_worker,
                             DomainHandle target_domain,
                             const Queue::Message& message,
                             const std::function<void(const Queue::Message&)>& callback) const;

  // Experimental trusted-host broker boundary. The original requester is
  // bound by the trusted host, not supplied by an untrusted message header.
  // Requires admission for requester -> broker,
  // requester -> target and broker -> target; dispatch exactly once.
  // All three checks and the final callback share the tree dispatch gate.
  // Direct delivery and requester identity selection remain trusted-host only.
  [[nodiscard]] bool deliver_on_behalf_of(
      DomainHandle requester_domain, WorkerHandle requester_worker,
      DomainHandle broker_domain, WorkerHandle broker_worker,
      DomainHandle target_domain, const Queue::Message& message,
      const std::function<void(const Queue::Message&)>& callback) const;

 private:
  friend class ProcessMessageAdmission;
  friend class ProcessPoolMessageAdmission;
  friend class MessageAdmissionQueue;
  friend class MultinodeMessageAdmission;
  // Shared predicate for preflight snapshots and final admission. The
  // snapshot does not confer authority beyond this check.
  [[nodiscard]] static bool admitted(const DomainTree& tree, const std::vector<MessageRoute>& routes,
                                     DomainHandle sender, WorkerHandle worker, DomainHandle target);
  [[nodiscard]] bool preflight(DomainHandle sender, WorkerHandle worker, DomainHandle target) const;
  const DomainTree& tree_;
  const std::vector<MessageRoute> routes_;
};

// Metadata is a snapshot for observation, not an authorization token.
struct MessageIdentity {
  DomainHandle domain;
  WorkerHandle worker;
};
struct QueuedMessageMetadata {
  MessageIdentity sender; // original requester for brokered messages
  DomainHandle target;
  std::optional<MessageIdentity> broker;
};
enum class QueueDispatchResult { empty, rejected, delivered, invalid_callback };

// Host-configured limits on pending work.
// Count pending items per exact directed policy leg, including same-domain
// legs, and once globally. Brokered items charge each distinct leg once.
// max_message_bytes bounds the sum of topic and body bytes per pending item.
// A zero count disables that capacity; zero bytes permits empty messages only.
struct MessageQueueLimits {
  std::size_t max_pending = 1024;
  std::size_t max_pending_per_route = 64;
  std::size_t max_message_bytes = 128 * 1024;
  // Aggregate pending topic + body sizes per queue; excludes in-flight items,
  // allocator overhead and caller buffers. Brokered items charge once.
  std::size_t max_pending_bytes = 16 * 1024 * 1024;
};

// Experimental trusted-host in-process FIFO; tree must outlive the queue.
// Route policy is an owned snapshot. Only enqueue can insert an item, and
// no dispatch API accepts caller-supplied replacement metadata. Capacity denial
// returns false without eviction or waiting for space (tree gate may block).
// Limits apply to pending items only. Not transport authentication or a scheduler.
class WORKERS_API MessageAdmissionQueue final {
 public:
  explicit MessageAdmissionQueue(const DomainTree& tree, std::vector<MessageRoute> routes = {},
                                 MessageQueueLimits limits = {});
  MessageAdmissionQueue(const MessageAdmissionQueue&) = delete;
  MessageAdmissionQueue& operator=(const MessageAdmissionQueue&) = delete;
  [[nodiscard]] bool enqueue(DomainHandle sender, WorkerHandle worker,
                             DomainHandle target, const Queue::Message& message);
  [[nodiscard]] bool enqueue_on_behalf_of(
      DomainHandle requester, WorkerHandle requester_worker,
      DomainHandle broker, WorkerHandle broker_worker,
      DomainHandle target, const Queue::Message& message);
  // Revalidate on dispatch, consume one FIFO item even
  // if rejected or callback throws. Empty callback leaves queue unchanged.
  // Callback borrows read-only snapshots for the duration of invocation.
  // Same tree gate/reentrancy rules as MessageAdmission::deliver().
  [[nodiscard]] QueueDispatchResult try_dispatch(
      const std::function<void(const QueuedMessageMetadata&, const Queue::Message&)>& callback);
 private:
  friend class ProcessMessageAdmission;
  friend class ProcessPoolMessageAdmission;
  friend class MultinodeMessageAdmission;
  struct Item {
    QueuedMessageMetadata metadata;
    Queue::Message message;
  };
  const DomainTree& tree_;
  const std::vector<MessageRoute> routes_;
  const MessageQueueLimits limits_;
  [[nodiscard]] bool has_capacity(const QueuedMessageMetadata& metadata,
                                  const Queue::Message& message) const;
  // Both are guarded by tree_.dispatch_mutex_.
  std::deque<Item> pending_;
  std::size_t pending_bytes_ = 0;
};

} // namespace Workers::runtime
