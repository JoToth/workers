#include <Workers/runtime/multinode_message_admission.hpp>
#include <utility>

namespace Workers::runtime {

// Keep one library-owned definition instead of weak inline copies in both
// the shared library and its consumers. The identity remains an aggregate.
bool operator==(const MultinodeSessionIdentity&,
                const MultinodeSessionIdentity&) noexcept = default;

MultinodeSessionSource::MultinodeSessionSource(MultinodeReplayLimits limits) noexcept
    : limits_(limits) {}
MultinodeSessionSource::~MultinodeSessionSource() = default;

MultinodeMessageAdmission::MultinodeMessageAdmission(
    const DomainTree& tree, MultinodeSessionSource& source,
    MultinodeSessionIdentity expected, MessageIdentity sender,
    std::vector<MessageRoute> routes)
    : source_(source), expected_(std::move(expected)), sender_(sender),
      admission_(tree, std::move(routes)) {}

bool MultinodeMessageAdmission::try_dispatch(
    DomainHandle target,
    const std::function<void(const Queue::Message&)>& callback) {
  if (!callback) return false;
  if (source_.dispatch_active_.test_and_set(std::memory_order_acquire)) return false;
  // Only the successful entrant owns this guard. Release on every return and
  // exception, including virtual receive and the user callback. Unlike a mutex
  // try_lock, atomic_flag is well-defined for same-thread reentrancy.
  struct DispatchGuard {
    std::atomic_flag& active;
    ~DispatchGuard() { active.clear(std::memory_order_release); }
  } guard{source_.dispatch_active_};
  const auto record = source_.receive();
  if (!record) return false;
  if (!record->authenticated_session) return false;
  const auto& session = *record->authenticated_session;
  if (session.trust_root.empty() || session.peer.empty() || session.session.empty()) return false;
  if (session != expected_) return false;
  if (!record->envelope || !record->verified_envelope) return false;
  const auto& header = *record->envelope;
  const auto& verified = *record->verified_envelope;
  if (verified.session != session || header.version != 1 || header.sequence == 0) return false;
  if (verified.header.version != header.version || verified.header.sequence != header.sequence) return false;
  if (header.sender.domain != sender_.domain || header.sender.worker != sender_.worker || header.target != target) return false;
  if (verified.header.sender.domain != header.sender.domain ||
      verified.header.sender.worker != header.sender.worker || verified.header.target != header.target) return false;
  if (verified.message.topic != record->message.topic || verified.message.body != record->message.body) return false;

  const auto& limits = source_.limits_;
  if (session.trust_root.size() > limits.max_identity_component_bytes ||
      session.peer.size() > limits.max_identity_component_bytes ||
      session.session.size() > limits.max_identity_component_bytes) return false;
  const auto key = std::tie(session.trust_root, session.peer, session.session);
  const auto found = source_.last_sequences_.find(key);
  if (found == source_.last_sequences_.end()) {
    if (source_.last_sequences_.size() >= limits.max_sessions) return false;
    const auto available = limits.max_retained_identity_bytes - source_.retained_identity_bytes_;
    if (session.trust_root.size() > available ||
        session.peer.size() > available - session.trust_root.size() ||
        session.session.size() > available - session.trust_root.size() - session.peer.size()) return false;
    source_.last_sequences_.emplace(key, header.sequence);
    // Charge only successful new keys; existing keys never consume more bytes.
    source_.retained_identity_bytes_ += session.trust_root.size() + session.peer.size() + session.session.size();
  } else {
    if (header.sequence <= found->second) return false;
    found->second = header.sequence;
  }
  return admission_.deliver(sender_.domain, sender_.worker, target,
                            record->message, callback);
}

bool MultinodeMessageAdmission::try_enqueue(DomainHandle target, MessageAdmissionQueue& queue) {
  if (&queue.tree_ != &admission_.tree_) return false;
  bool queued = false;
  // Reuse the source guard and spend the verified sequence before attempting
  // queue admission. Same-tree enqueue recursively acquires the tree gate.
  return try_dispatch(target, [&](const Queue::Message& message) {
    queued = queue.enqueue(sender_.domain, sender_.worker, target, message);
  }) && queued;
}

} // namespace Workers::runtime
