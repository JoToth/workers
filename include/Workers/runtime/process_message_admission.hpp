#pragma once
#include <Workers/process/process_worker.hpp>
#include <Workers/process/process_pool.hpp>
#include <Workers/runtime/message_admission.hpp>

namespace Workers::runtime {
// Experimental trusted-host, one-shot ProcessWorker session adapter. The tree
// and the non-movable ProcessWorker must outlive this adapter. The host binds
// the identity, expected wire tag and route snapshot; never construct a binding
// from a child-provided identity claim. The tag is not a credential.
// Slice 12 envelope contract:
// tag (1 byte), version (1 byte, value 1), body length (4 bytes unsigned
// little-endian), then exactly that many opaque body bytes (maximum 64 KiB).
// The target and topic are host-selected, not decoded from wire. The outer
// ProcessWorker frame size limit also applies. No legacy format fallback.
// This request/reply seam is not a general child-initiated transport, and
// does not prove which OS process holds the other end of the private channel.
// The host must prevent delegation/leakage of the child channel and coordinate
// session shutdown; managed pool replacement is covered by the separate
// ProcessPoolMessageAdmission adapter below.
class WORKERS_API ProcessMessageAdmission final {
 public:
  ProcessMessageAdmission(const DomainTree& tree, process::ProcessWorker& session,
                          MessageIdentity sender, std::uint8_t expected_sender_tag,
                          std::vector<MessageRoute> routes = {});
  ProcessMessageAdmission(const ProcessMessageAdmission&) = delete;
  ProcessMessageAdmission& operator=(const ProcessMessageAdmission&) = delete;
  // Only receives responses via the bound ProcessWorker; never accepts a
  // caller-supplied Response. This adapter does not acquire the tree gate during IPC.
  // Check a coherent logical policy snapshot before IPC, without taking the
  // callback gate. Concurrent invalidation cannot cancel admitted IPC.
  // On successful receipt, recheck tree policy and observed session state
  // before invoking the callback. This is not a shutdown/draining barrier.
  // Existing callback lock-order restrictions still apply; do not call this
  // from a callback that must wait on the same session or a cyclic dependency.
  [[nodiscard]] bool request_and_deliver(
      DomainHandle target, std::string topic, std::span<const std::byte> request,
      const std::function<void(const MessageIdentity&, const Queue::Message&)>& callback) const;
  // Trusted-host forwarding into a FIFO of this exact tree. Preserve the bound
  // sender and selected target; both route snapshots must authorize the IPC.
  // True means insertion only; FIFO dispatch rechecks logical policy, not
  // physical child/slot lifetime. Capacity may reject after IPC.
  [[nodiscard]] bool request_and_enqueue(
      DomainHandle target, std::string topic, std::span<const std::byte> request,
      MessageAdmissionQueue& queue) const;
 private:
  process::ProcessWorker& session_;
  const MessageIdentity sender_;
  const std::uint8_t expected_sender_tag_;
  const MessageAdmission admission_;
};
// Experimental trusted-host binding to one current pool slot lifetime.
// The pool and tree must outlive the adapter. Capture the handle from this
// exact pool; a replacement requires an explicit new host binding.
// Check a logical policy snapshot and the captured generation before IPC,
// then revalidate both under the tree-then-pool
// gates immediately before dispatch; reject a child observed no longer running.
// Shutdown and supervision drain callbacks and refuse same-pool reentrant
// mutation. Same-pool queries and same-tree nesting are supported. Callbacks
// must not wait on another thread needing either gate (including joining a
// supervision monitor), or form cross-tree/pool cyclic dependencies. A child
// can exit independently during a callback.
class WORKERS_API ProcessPoolMessageAdmission final {
 public:
  ProcessPoolMessageAdmission(const DomainTree& tree, process::ProcessPool& pool,
                              std::size_t slot_index, MessageIdentity sender,
                              std::uint8_t expected_sender_tag,
                              std::vector<MessageRoute> routes = {});
  ProcessPoolMessageAdmission(const ProcessPoolMessageAdmission&) = delete;
  ProcessPoolMessageAdmission& operator=(const ProcessPoolMessageAdmission&) = delete;
  [[nodiscard]] bool request_and_deliver(
      DomainHandle target, std::string topic, std::span<const std::byte> request,
      const std::function<void(const MessageIdentity&, const Queue::Message&)>& callback) const;
  // Trusted-host forwarding into a FIFO of this exact tree. Preserve the bound
  // sender and selected target; both route snapshots must authorize the IPC.
  // True means insertion only; FIFO dispatch rechecks logical policy, not
  // physical child/slot lifetime. Capacity may reject after IPC.
  [[nodiscard]] bool request_and_enqueue(
      DomainHandle target, std::string topic, std::span<const std::byte> request,
      MessageAdmissionQueue& queue) const;
 private:
  process::ProcessPool& pool_;
  const std::optional<process::ProcessPool::SlotHandle> slot_;
  const MessageIdentity sender_;
  const std::uint8_t expected_sender_tag_;
  const MessageAdmission admission_;
};
} // namespace Workers::runtime
