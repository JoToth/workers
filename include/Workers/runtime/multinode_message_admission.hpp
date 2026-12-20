#pragma once

#include <Workers/runtime/message_admission.hpp>
#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <tuple>
#include <string>

namespace Workers::runtime {

// Canonical identifiers issued by the trusted transport backend: trust anchor,
// verified principal and unique authenticated connection incarnation.
// Never derive these identifiers from a peer's message or Connector::id().
struct MultinodeSessionIdentity {
  std::string trust_root;
  std::string peer;
  std::string session;
  friend WORKERS_API bool operator==(const MultinodeSessionIdentity&,
                                    const MultinodeSessionIdentity&) noexcept;
};

// Canonical application header; remote names are resolved by the trusted
// decoder to local generational handles, not treated as wire credentials.
struct MultinodeEnvelopeHeader {
  std::uint32_t version;
  std::uint64_t sequence;
  MessageIdentity sender;
  DomainHandle target;
};
// Independent evidence from the authenticated channel. Never synthesize
// this evidence from the decoded record being checked.
struct MultinodeVerifiedEnvelope {
  MultinodeSessionIdentity session;
  MultinodeEnvelopeHeader header;
  Queue::Message message;
};
struct MultinodeReceivedMessage {
  // Absent if the backend cannot authenticate this record. The metadata must
  // come from the trusted transport, NEVER from decoded message contents.
  std::optional<MultinodeSessionIdentity> authenticated_session;
  Queue::Message message;
  std::optional<MultinodeEnvelopeHeader> envelope;
  std::optional<MultinodeVerifiedEnvelope> verified_envelope;
};

// Bound retained replay entries and each identity component's byte length.
// No eviction: when full, existing sessions can progress but new ones are
// denied. Zero sessions disables dispatch; zero identity bytes allows none.
struct MultinodeReplayLimits {
  std::size_t max_sessions = 1024;
  std::size_t max_identity_component_bytes = 4096;
  // Aggregate retained key string sizes per source; excludes transient
  // records, adapter configuration and allocator overhead.
  std::size_t max_retained_identity_bytes = 1024 * 1024;
};

// Trusted host extension point, NOT a TLS implementation. A conforming backend
// verifies credentials and proof of possession against configured trust roots
// and binds each record to its actual authenticated session. See the transport
// contract in docs/internal/multinode_internals.md.
class WORKERS_API MultinodeSessionSource {
 public:
  explicit MultinodeSessionSource(MultinodeReplayLimits limits = {}) noexcept;
  virtual ~MultinodeSessionSource();
  MultinodeSessionSource(const MultinodeSessionSource&) = delete;
  MultinodeSessionSource& operator=(const MultinodeSessionSource&) = delete;
  MultinodeSessionSource(MultinodeSessionSource&&) = delete;
  MultinodeSessionSource& operator=(MultinodeSessionSource&&) = delete;
  // nullopt means no record available (including transport failure/closure).
  // Retain one source for the lifetime of a session, including adapter
  // rebinding; never reuse an authenticated session ID.
  virtual std::optional<MultinodeReceivedMessage> receive() = 0;

 private:
  friend class MultinodeMessageAdmission;
  // Retained across adapters. The admission gate covers receive through
  // callback unwind; direct receive and source lifetime remain host-coordinated.
  std::atomic_flag dispatch_active_ = ATOMIC_FLAG_INIT;
  const MultinodeReplayLimits limits_;
  // Transparent comparison supports lookup with borrowed string references.
  std::map<std::tuple<std::string, std::string, std::string>, std::uint64_t,
           std::less<>> last_sequences_;
  std::size_t retained_identity_bytes_ = 0;
};

// Immutable host-configured binding for exactly one authenticated session.
// Neither the logical identity nor the expected peer/session is supplied by
// an incoming message. The target is selected by the trusted host.
// Tree and source must outlive the adapter. At most one dispatch per source
// may be active across all adapters and calling threads. Busy and reentrant
// dispatch fail without receiving a record. Direct source calls and object
// lifetime remain host-coordinated; this is not a network scheduler.
class WORKERS_API MultinodeMessageAdmission final {
 public:
  MultinodeMessageAdmission(const DomainTree& tree, MultinodeSessionSource& source,
                            MultinodeSessionIdentity expected, MessageIdentity sender,
                            std::vector<MessageRoute> routes = {});
  MultinodeMessageAdmission(const MultinodeMessageAdmission&) = delete;
  MultinodeMessageAdmission& operator=(const MultinodeMessageAdmission&) = delete;

  // Consume at most one record. Refuse missing authentication, empty identity
  // components or mismatched trust root, peer or session, then apply common
  // current logical admission. Slice 15 contract: require matching verified
  // envelope evidence, version 1, exact sender/target and strictly increasing
  // nonzero sequence per source/session. Consume an authenticated bound
  // sequence before logical admission, even on denial or callback exception.
  // An empty callback or busy source must not consume a record.
  // Callback exceptions propagate without retry. A denied record is consumed.
  [[nodiscard]] bool try_dispatch(
      DomainHandle target,
      const std::function<void(const Queue::Message&)>& callback);
  // Forward one verified record into a FIFO of this exact tree, retaining
  // the bound sender and host-selected target. Foreign queues consume nothing.
  // Once verified and bound, a sequence is spent even if queue policy/capacity denies it.
  // True means insertion only, not subsequent delivery or remote ACK.
  [[nodiscard]] bool try_enqueue(DomainHandle target, MessageAdmissionQueue& queue);

 private:
  MultinodeSessionSource& source_;
  const MultinodeSessionIdentity expected_;
  const MessageIdentity sender_;
  const MessageAdmission admission_;
};

} // namespace Workers::runtime
