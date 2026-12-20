#include <Workers/runtime/process_message_admission.hpp>
#include "callback_reservation.hpp"
#include <utility>

namespace Workers::runtime {
namespace {
std::optional<Queue::Message> decode_response(const process::Response& response,
    std::uint8_t expected_sender_tag, std::string topic) {
  constexpr std::size_t header_size = 6;
  constexpr std::uint32_t max_body_size = 64 * 1024;
  if (!response.status || response.payload.size() < header_size) return std::nullopt;
  if (std::to_integer<std::uint8_t>(response.payload.front()) != expected_sender_tag) return std::nullopt;
  if (response.payload[1] != std::byte{1}) return std::nullopt;
  std::uint32_t declared_size = 0;
  for (unsigned i = 0; i < 4; ++i)
    declared_size |= std::to_integer<std::uint32_t>(response.payload[2 + i]) << (8 * i);
  if (declared_size > max_body_size || response.payload.size() - header_size != declared_size)
    return std::nullopt;
  Queue::Message message{std::move(topic), {}};
  message.body.reserve(declared_size);
  for (std::size_t i = header_size; i < response.payload.size(); ++i)
    message.body.push_back(std::to_integer<std::uint8_t>(response.payload[i]));
  return message;
}
} // namespace

ProcessMessageAdmission::ProcessMessageAdmission(
    const DomainTree& tree, process::ProcessWorker& session, MessageIdentity sender,
    std::uint8_t expected_sender_tag, std::vector<MessageRoute> routes)
    : session_(session), sender_(sender), expected_sender_tag_(expected_sender_tag),
      admission_(tree, std::move(routes)) {}

bool ProcessMessageAdmission::request_and_deliver(
    DomainHandle target, std::string topic, std::span<const std::byte> request,
    const std::function<void(const MessageIdentity&, const Queue::Message&)>& callback) const {
  if (!callback) return false;
  if (!admission_.preflight(sender_.domain, sender_.worker, target)) return false;
  const auto response = session_.request(request);
  const auto message = decode_response(response, expected_sender_tag_, std::move(topic));
  if (!message) return false;
  bool dispatched = false;
  const bool admitted = admission_.deliver(sender_.domain, sender_.worker, target, *message,
      [&](const Queue::Message& delivered) {
        std::unique_lock lock(session_.delivery_mutex_);
        Workers::detail::CallbackReservation::wait_turn(lock, session_.delivery_depth_);
        if (session_.state() != process::State::running) return;
        const Workers::detail::CallbackReservation scope(lock, session_.delivery_depth_);
        callback(sender_, delivered);
        dispatched = true;
      });
  return admitted && dispatched;
}

ProcessPoolMessageAdmission::ProcessPoolMessageAdmission(
    const DomainTree& tree, process::ProcessPool& pool, std::size_t slot_index,
    MessageIdentity sender, std::uint8_t expected_sender_tag,
    std::vector<MessageRoute> routes)
    : pool_(pool), slot_(pool.slot_handle(slot_index)), sender_(sender),
      expected_sender_tag_(expected_sender_tag), admission_(tree, std::move(routes)) {}

bool ProcessPoolMessageAdmission::request_and_deliver(
    DomainHandle target, std::string topic, std::span<const std::byte> request,
    const std::function<void(const MessageIdentity&, const Queue::Message&)>& callback) const {
  if (!callback || !slot_) return false;
  if (!admission_.preflight(sender_.domain, sender_.worker, target)) return false;
  process::Response response;
  {
    // Pin owned ProcessWorker for IPC, never retain a raw pointer after unlock.
    std::scoped_lock lock(pool_.lifecycle_mutex_);
    if (!pool_.is_current_locked(*slot_)) return false;
    response = pool_.workers_[slot_->slot_index]->request(request);
  }
  const auto message = decode_response(response, expected_sender_tag_, std::move(topic));
  if (!message) return false;
  // MessageAdmission reserves tree admission before entering this wrapper.
  // Never wait for the tree while holding the pool gate during initial IPC.
  bool dispatched = false;
  const bool admitted = admission_.deliver(sender_.domain, sender_.worker, target, *message,
      [&](const Queue::Message& delivered) {
        std::unique_lock lock(pool_.lifecycle_mutex_);
        Workers::detail::CallbackReservation::wait_turn(lock, pool_.dispatch_depth_);
        if (!pool_.is_current_locked(*slot_)) return;
        if (pool_.workers_[slot_->slot_index]->state() != process::State::running) return;
        const Workers::detail::CallbackReservation scope(lock, pool_.dispatch_depth_);
        callback(sender_, delivered);
        dispatched = true;
      });
  return admitted && dispatched;
}
// A foreign tree must never be reached while holding the adapter's tree gate.
// Queue policy preflight is a snapshot, not a reservation. The existing
// delivery path retains all session/slot, envelope and final policy checks.
bool ProcessMessageAdmission::request_and_enqueue(
    DomainHandle target, std::string topic, std::span<const std::byte> request,
    MessageAdmissionQueue& queue) const {
  if (&queue.tree_ != &admission_.tree_) return false;
  if (!MessageAdmission::admitted(queue.tree_, queue.routes_, sender_.domain, sender_.worker, target)) return false;
  bool queued = false;
  return request_and_deliver(target, std::move(topic), request,
      [&](const MessageIdentity& sender, const Queue::Message& message) {
        queued = queue.enqueue(sender.domain, sender.worker, target, message);
      }) && queued;
}
bool ProcessPoolMessageAdmission::request_and_enqueue(
    DomainHandle target, std::string topic, std::span<const std::byte> request,
    MessageAdmissionQueue& queue) const {
  if (&queue.tree_ != &admission_.tree_) return false;
  if (!MessageAdmission::admitted(queue.tree_, queue.routes_, sender_.domain, sender_.worker, target)) return false;
  bool queued = false;
  return request_and_deliver(target, std::move(topic), request,
      [&](const MessageIdentity& sender, const Queue::Message& message) {
        queued = queue.enqueue(sender.domain, sender.worker, target, message);
      }) && queued;
}
} // namespace Workers::runtime
