#include <Workers/runtime/message_admission.hpp>
#include "callback_reservation.hpp"

#include <algorithm>
#include <utility>

namespace Workers::runtime {
namespace {
// A pending item occupies each of its distinct policy legs once. The
// boolean union also handles requester/broker/target identity coincidences.
bool occupies_route(const QueuedMessageMetadata& metadata, DomainHandle sender,
                    DomainHandle target) {
  return (metadata.sender.domain == sender && metadata.target == target) ||
         (metadata.broker &&
          ((metadata.sender.domain == sender && metadata.broker->domain == target) ||
           (metadata.broker->domain == sender && metadata.target == target)));
}
} // namespace

// Endpoint authorization is sampled under the tree state mutex; routes
// are immutable. Final validation establishes a dispatch reservation.
bool MessageAdmission::admitted(const DomainTree& tree, const std::vector<MessageRoute>& routes,
                                DomainHandle sender, WorkerHandle worker, DomainHandle target) {
  if (!tree.message_endpoints_permitted(sender, worker, target)) return false;
  if (sender == target) return true;
  for (const auto& route : routes) {
    if (route.sender == sender && route.target == target) return true;
  }
  return false;
}

bool MessageAdmission::preflight(DomainHandle sender, WorkerHandle worker, DomainHandle target) const {
  return admitted(tree_, routes_, sender, worker, target);
}

MessageAdmission::MessageAdmission(const DomainTree& tree) noexcept : tree_(tree) {}

MessageAdmission::MessageAdmission(const DomainTree& tree, std::vector<MessageRoute> routes)
    : tree_(tree), routes_(std::move(routes)) {}

bool MessageAdmission::deliver(DomainHandle claimed_sender_domain,
                               WorkerHandle sender_worker,
                               DomainHandle target_domain,
                               const Queue::Message& message,
                               const std::function<void(const Queue::Message&)>& callback) const {
  std::unique_lock dispatch_lock(tree_.dispatch_mutex_);
  Workers::detail::CallbackReservation::wait_turn(dispatch_lock, tree_.dispatch_depth_);
  if (!admitted(tree_, routes_, claimed_sender_domain, sender_worker, target_domain)) return false;
  if (!callback) return false;
  const Workers::detail::CallbackReservation scope(dispatch_lock, tree_.dispatch_depth_);
  callback(message);
  return true;
}

bool MessageAdmission::deliver_on_behalf_of(
    DomainHandle requester_domain, WorkerHandle requester_worker,
    DomainHandle broker_domain, WorkerHandle broker_worker,
    DomainHandle target_domain, const Queue::Message& message,
    const std::function<void(const Queue::Message&)>& callback) const {
  std::unique_lock dispatch_lock(tree_.dispatch_mutex_);
  Workers::detail::CallbackReservation::wait_turn(dispatch_lock, tree_.dispatch_depth_);
  if (!admitted(tree_, routes_, requester_domain, requester_worker, broker_domain)) return false;
  if (!admitted(tree_, routes_, requester_domain, requester_worker, target_domain)) return false;
  if (!admitted(tree_, routes_, broker_domain, broker_worker, target_domain)) return false;
  if (!callback) return false;
  const Workers::detail::CallbackReservation scope(dispatch_lock, tree_.dispatch_depth_);
  callback(message);
  return true;
}

MessageAdmissionQueue::MessageAdmissionQueue(const DomainTree& tree, std::vector<MessageRoute> routes,
                                             MessageQueueLimits limits)
    : tree_(tree), routes_(std::move(routes)), limits_(limits) {}

bool MessageAdmissionQueue::has_capacity(const QueuedMessageMetadata& metadata,
                                         const Queue::Message& message) const {
  if (pending_.size() >= limits_.max_pending) return false;
  // Subtraction after the first bound check avoids size_t addition overflow.
  const auto available = std::min(limits_.max_message_bytes,
                                  limits_.max_pending_bytes - pending_bytes_);
  if (message.topic.size() > available ||
      message.body.size() > available - message.topic.size()) return false;
  const auto route_has_capacity = [&](DomainHandle sender, DomainHandle target) {
    std::size_t count = 0;
    for (const auto& item : pending_) {
      if (occupies_route(item.metadata, sender, target)) ++count;
    }
    return count < limits_.max_pending_per_route;
  };
  if (!route_has_capacity(metadata.sender.domain, metadata.target)) return false;
  if (metadata.broker) {
    if (!route_has_capacity(metadata.sender.domain, metadata.broker->domain)) return false;
    if (!route_has_capacity(metadata.broker->domain, metadata.target)) return false;
  }
  return true;
}

bool MessageAdmissionQueue::enqueue(DomainHandle sender, WorkerHandle worker,
                                    DomainHandle target, const Queue::Message& message) {
  std::lock_guard dispatch_lock(tree_.dispatch_mutex_);
  if (!MessageAdmission::admitted(tree_, routes_, sender, worker, target)) return false;
  const QueuedMessageMetadata metadata{{sender, worker}, target, std::nullopt};
  if (!has_capacity(metadata, message)) return false;
  pending_.push_back(Item{metadata, message});
  // Charge only after insertion succeeds; has_capacity bounds the sum.
  pending_bytes_ += message.topic.size() + message.body.size();
  return true;
}

bool MessageAdmissionQueue::enqueue_on_behalf_of(
    DomainHandle requester, WorkerHandle requester_worker,
    DomainHandle broker, WorkerHandle broker_worker,
    DomainHandle target, const Queue::Message& message) {
  std::lock_guard dispatch_lock(tree_.dispatch_mutex_);
  if (!MessageAdmission::admitted(tree_, routes_, requester, requester_worker, broker)) return false;
  if (!MessageAdmission::admitted(tree_, routes_, requester, requester_worker, target)) return false;
  if (!MessageAdmission::admitted(tree_, routes_, broker, broker_worker, target)) return false;
  const QueuedMessageMetadata metadata{{requester, requester_worker}, target, MessageIdentity{broker, broker_worker}};
  if (!has_capacity(metadata, message)) return false;
  pending_.push_back(Item{metadata, message});
  // Charge only after insertion succeeds; has_capacity bounds the sum.
  pending_bytes_ += message.topic.size() + message.body.size();
  return true;
}

QueueDispatchResult MessageAdmissionQueue::try_dispatch(
    const std::function<void(const QueuedMessageMetadata&, const Queue::Message&)>& callback) {
  std::unique_lock dispatch_lock(tree_.dispatch_mutex_);
  Workers::detail::CallbackReservation::wait_turn(dispatch_lock, tree_.dispatch_depth_);
  if (!callback) return QueueDispatchResult::invalid_callback;
  if (pending_.empty()) return QueueDispatchResult::empty;
  const auto item = std::move(pending_.front());
  pending_.pop_front();
  pending_bytes_ -= item.message.topic.size() + item.message.body.size();
  // Revalidate the original identities against current policy under the
  // gate used to establish the callback reservation before unlocking.
  const auto& metadata = item.metadata;
  if (!MessageAdmission::admitted(tree_, routes_, metadata.sender.domain, metadata.sender.worker, metadata.target))
    return QueueDispatchResult::rejected;
  if (metadata.broker) {
    const auto& broker = *metadata.broker;
    if (!MessageAdmission::admitted(tree_, routes_, metadata.sender.domain, metadata.sender.worker, broker.domain))
      return QueueDispatchResult::rejected;
    if (!MessageAdmission::admitted(tree_, routes_, broker.domain, broker.worker, metadata.target))
      return QueueDispatchResult::rejected;
  }
  const Workers::detail::CallbackReservation scope(dispatch_lock, tree_.dispatch_depth_);
  callback(item.metadata, item.message);
  return QueueDispatchResult::delivered;
}

} // namespace Workers::runtime
