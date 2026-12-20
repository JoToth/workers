#pragma once

#include <Workers/runtime/domain_capabilities.hpp>
#include <Workers/runtime/domain_resources.hpp>

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <vector>

namespace Workers::runtime {

// Opaque, generation-aware identities. A handle is valid only in the tree
// (future supervisor) that created it. These are structural IDs, not PIDs.
class DomainHandle {
 public:
  friend bool operator==(const DomainHandle&, const DomainHandle&);
 private:
  friend class DomainTree;
  DomainHandle(std::uint64_t owner, std::size_t slot, std::uint64_t generation)
      : owner_(owner), slot_(slot), generation_(generation) {}
  std::uint64_t owner_;
  std::size_t slot_;
  std::uint64_t generation_;
};

class WorkerHandle {
 public:
  friend bool operator==(const WorkerHandle&, const WorkerHandle&) = default;
 private:
  friend class DomainTree;
  WorkerHandle(std::uint64_t owner, std::size_t slot, std::uint64_t generation)
      : owner_(owner), slot_(slot), generation_(generation) {}
  std::uint64_t owner_;
  std::size_t slot_;
  std::uint64_t generation_;
};

// An in-memory ownership tree, NOT an OS sandbox, scheduler or process pool.
// Methods are synchronized and handles are rejected after subtree teardown.
class DomainTree final {
 public:
  DomainTree();
  explicit DomainTree(ResourceLimits host_limits);
  DomainTree(const DomainTree&) = delete;
  DomainTree& operator=(const DomainTree&) = delete;
  DomainTree(DomainTree&&) = delete;
  DomainTree& operator=(DomainTree&&) = delete;

  [[nodiscard]] DomainHandle root() const;
  [[nodiscard]] std::optional<DomainHandle> create_child(DomainHandle parent);
  [[nodiscard]] std::optional<DomainHandle> create_child(DomainHandle parent, CapabilitySet grant);
  [[nodiscard]] std::optional<DomainHandle> create_child(DomainHandle parent, CapabilitySet grant, ResourceLimits limits);
  [[nodiscard]] bool reserve_resources(DomainHandle domain, ResourceAmounts amount);
  [[nodiscard]] bool release_resources(DomainHandle domain, ResourceAmounts amount);
  [[nodiscard]] std::optional<ResourceAmounts> resource_usage(DomainHandle domain) const;
  [[nodiscard]] std::optional<CapabilitySet> effective_capabilities(DomainHandle domain) const;
  // Trusted host only. Monotonically remove a capability from a live domain
  // and its live descendants. Idempotent for a valid domain/capability pair.
  // Rejects invalid handles and unknown capability values without mutation.
  // Waits for synchronous message dispatch on this tree to finish. Refuses
  // same-thread invalidation from an active dispatch on this tree.
  [[nodiscard]] bool revoke_capability(DomainHandle domain, Capability capability);
  [[nodiscard]] std::optional<WorkerHandle> attach_worker(DomainHandle domain);
  [[nodiscard]] std::optional<DomainHandle> parent(DomainHandle domain) const;
  [[nodiscard]] bool is_live(DomainHandle domain) const;
  [[nodiscard]] bool is_worker_live(WorkerHandle worker) const;
  // Checks exact live worker/domain ownership under the DomainTree lock.
  // This is a logical host-side identity check, not peer authentication.
  [[nodiscard]] bool owns_worker(DomainHandle domain, WorkerHandle worker) const;
  // Atomic logical admission check under the DomainTree lock.
  [[nodiscard]] bool can_spawn_process(DomainHandle domain, WorkerHandle worker) const;
  [[nodiscard]] std::size_t worker_count(DomainHandle domain) const;
  [[nodiscard]] bool is_ancestor(DomainHandle ancestor, DomainHandle descendant) const;
  // Same dispatch barrier and reentrancy rule as revoke_capability().
  [[nodiscard]] bool stop_subtree(DomainHandle domain);

 private:
  friend class MessageAdmission;
  friend class MessageAdmissionQueue;
  friend class ProcessPoolDomainLifecycle;
  struct DomainSlot {
    std::size_t parent;
    std::uint64_t generation;
    bool live;
    CapabilitySet rights;
    ResourceLimits limits;
    ResourceAmounts own_usage;
    ResourceAmounts subtree_usage;
  };
  struct WorkerSlot {
    std::size_t domain;
    std::uint64_t generation;
    bool live;
  };
  // Snapshot of the live endpoints and capabilities, independent of the
  // callback gate. The caller must still check its immutable route policy.
  [[nodiscard]] bool message_endpoints_permitted(DomainHandle sender, WorkerHandle worker,
                                                  DomainHandle target) const;
  [[nodiscard]] bool valid(DomainHandle domain) const;
  [[nodiscard]] bool valid(WorkerHandle worker) const;
  [[nodiscard]] DomainHandle handle(std::size_t slot) const;
  [[nodiscard]] std::optional<DomainHandle> create_child_locked(DomainHandle parent, CapabilitySet grant, ResourceLimits limits);

  const std::uint64_t owner_;
  // Lock order: dispatch gate before state mutex; never hold the state
  // mutex while invoking a callback. Depth is protected by the gate.
  mutable std::recursive_mutex dispatch_mutex_;
  mutable std::size_t dispatch_depth_ = 0;
  mutable std::mutex mutex_;
  std::vector<DomainSlot> domains_;
  std::vector<WorkerSlot> workers_;
};

} // namespace Workers::runtime
