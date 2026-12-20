#include "callback_reservation.hpp"
#include <Workers/runtime/domain_tree.hpp>

#include <atomic>
#include <limits>

namespace Workers::runtime {
// Centralize generation-aware domain identity comparison in one production
// translation unit. This avoids uncovered compiler-generated defaulted
// comparison instances in instrumented public headers.
bool operator==(const DomainHandle& lhs, const DomainHandle& rhs) {
  return lhs.owner_ == rhs.owner_ && lhs.slot_ == rhs.slot_ &&
         lhs.generation_ == rhs.generation_;
}

namespace {
std::atomic<std::uint64_t> next_owner{1};
constexpr auto none = std::numeric_limits<std::size_t>::max();

CapabilitySet host_rights() {
  return CapabilitySet::of({Capability::create_domain,
                           Capability::filesystem_read, Capability::filesystem_write,
                           Capability::network_egress, Capability::host_api,
                           Capability::process_spawn, Capability::message_send,
                           Capability::message_receive});
}

bool narrower(ResourceLimits child, ResourceLimits parent) {
  return child.max_depth <= parent.max_depth &&
         child.max_children <= parent.max_children &&
         child.max_descendants <= parent.max_descendants &&
         child.max_reserved_bytes <= parent.max_reserved_bytes &&
         child.max_reserved_processes <= parent.max_reserved_processes;
}

bool fits(ResourceAmounts current, ResourceAmounts amount, ResourceLimits limits) {
  return current.bytes <= limits.max_reserved_bytes &&
         current.processes <= limits.max_reserved_processes &&
         amount.bytes <= limits.max_reserved_bytes - current.bytes &&
         amount.processes <= limits.max_reserved_processes - current.processes;
}

bool covers(ResourceAmounts current, ResourceAmounts amount) {
  return current.bytes >= amount.bytes && current.processes >= amount.processes;
}
} // namespace

DomainTree::DomainTree() : DomainTree(ResourceLimits{}) {}

DomainTree::DomainTree(ResourceLimits host_limits)
    : owner_(next_owner.fetch_add(1)),
      domains_{{none, 1, true, host_rights(), host_limits, {}, {}}} {}

bool DomainTree::valid(DomainHandle domain) const {
  return domain.owner_ == owner_ && domain.slot_ < domains_.size() &&
         domains_[domain.slot_].live && domains_[domain.slot_].generation == domain.generation_;
}

bool DomainTree::valid(WorkerHandle worker) const {
  return worker.owner_ == owner_ && worker.slot_ < workers_.size() &&
         workers_[worker.slot_].live && workers_[worker.slot_].generation == worker.generation_;
}

DomainHandle DomainTree::handle(std::size_t slot) const {
  return {owner_, slot, domains_[slot].generation};
}

DomainHandle DomainTree::root() const {
  return {owner_, 0, 1};
}

std::optional<DomainHandle> DomainTree::create_child_locked(DomainHandle parent, CapabilitySet grant,
                                                             ResourceLimits limits) {
  if (!valid(parent) || !domains_[parent.slot_].rights.contains(Capability::create_domain) ||
      !grant.is_subset_of(domains_[parent.slot_].rights) ||
      !narrower(limits, domains_[parent.slot_].limits)) return std::nullopt;

  // Admission is validated against every ancestor while holding the tree lock.
  // A newly created node is a descendant of each ancestor on this path.
  std::size_t depth = 0;
  for (auto i = parent.slot_; i != none; i = domains_[i].parent) {
    if (depth == none) return std::nullopt;
    ++depth;
    if (depth > domains_[i].limits.max_depth) return std::nullopt;
  }
  if (depth > limits.max_depth) return std::nullopt;

  std::size_t direct = 0;
  for (const auto& node : domains_) {
    if (node.live && node.parent == parent.slot_) ++direct;
  }
  if (direct >= domains_[parent.slot_].limits.max_children) return std::nullopt;

  for (auto ancestor = parent.slot_; ancestor != none; ancestor = domains_[ancestor].parent) {
    std::size_t descendants = 0;
    for (std::size_t j = 1; j < domains_.size(); ++j) {
      if (!domains_[j].live) continue;
      auto cursor = domains_[j].parent;
      while (cursor != none && cursor != ancestor) cursor = domains_[cursor].parent;
      if (cursor == ancestor) ++descendants;
    }
    if (descendants >= domains_[ancestor].limits.max_descendants) return std::nullopt;
  }

  for (std::size_t i = 1; i < domains_.size(); ++i) {
    if (!domains_[i].live) {
      domains_[i] = {parent.slot_, domains_[i].generation + 1, true, grant, limits, {}, {}};
      return handle(i);
    }
  }
  domains_.push_back({parent.slot_, 1, true, grant, limits, {}, {}});
  return handle(domains_.size() - 1);
}

std::optional<DomainHandle> DomainTree::create_child(DomainHandle parent) {
  std::lock_guard lock(mutex_);
  if (!valid(parent)) return std::nullopt;
  return create_child_locked(parent, domains_[parent.slot_].rights, domains_[parent.slot_].limits);
}

std::optional<DomainHandle> DomainTree::create_child(DomainHandle parent, CapabilitySet grant) {
  std::lock_guard lock(mutex_);
  if (!valid(parent)) return std::nullopt;
  return create_child_locked(parent, grant, domains_[parent.slot_].limits);
}

std::optional<DomainHandle> DomainTree::create_child(DomainHandle parent, CapabilitySet grant,
                                                      ResourceLimits limits) {
  std::lock_guard lock(mutex_);
  return create_child_locked(parent, grant, limits);
}

bool DomainTree::reserve_resources(DomainHandle domain, ResourceAmounts amount) {
  std::lock_guard lock(mutex_);
  if (!valid(domain)) return false;
  for (auto i = domain.slot_; i != none; i = domains_[i].parent) {
    if (!fits(domains_[i].subtree_usage, amount, domains_[i].limits)) return false;
  }
  // Validation above makes all following increments safe and atomic.
  domains_[domain.slot_].own_usage.bytes += amount.bytes;
  domains_[domain.slot_].own_usage.processes += amount.processes;
  for (auto i = domain.slot_; i != none; i = domains_[i].parent) {
    domains_[i].subtree_usage.bytes += amount.bytes;
    domains_[i].subtree_usage.processes += amount.processes;
  }
  return true;
}

bool DomainTree::release_resources(DomainHandle domain, ResourceAmounts amount) {
  std::lock_guard lock(mutex_);
  if (!valid(domain) || !covers(domains_[domain.slot_].own_usage, amount)) return false;
  domains_[domain.slot_].own_usage.bytes -= amount.bytes;
  domains_[domain.slot_].own_usage.processes -= amount.processes;
  for (auto i = domain.slot_; i != none; i = domains_[i].parent) {
    domains_[i].subtree_usage.bytes -= amount.bytes;
    domains_[i].subtree_usage.processes -= amount.processes;
  }
  return true;
}

std::optional<ResourceAmounts> DomainTree::resource_usage(DomainHandle domain) const {
  std::lock_guard lock(mutex_);
  if (!valid(domain)) return std::nullopt;
  return domains_[domain.slot_].subtree_usage;
}

std::optional<CapabilitySet> DomainTree::effective_capabilities(DomainHandle domain) const {
  std::lock_guard lock(mutex_);
  if (!valid(domain)) return std::nullopt;
  return domains_[domain.slot_].rights;
}

std::optional<WorkerHandle> DomainTree::attach_worker(DomainHandle domain) {
  std::lock_guard lock(mutex_);
  if (!valid(domain)) return std::nullopt;
  for (std::size_t i = 0; i < workers_.size(); ++i) {
    if (!workers_[i].live) {
      workers_[i] = {domain.slot_, workers_[i].generation + 1, true};
      return WorkerHandle{owner_, i, workers_[i].generation};
    }
  }
  workers_.push_back({domain.slot_, 1, true});
  return WorkerHandle{owner_, workers_.size() - 1, 1};
}

std::optional<DomainHandle> DomainTree::parent(DomainHandle domain) const {
  std::lock_guard lock(mutex_);
  if (!valid(domain) || domains_[domain.slot_].parent == none) return std::nullopt;
  return handle(domains_[domain.slot_].parent);
}

bool DomainTree::revoke_capability(DomainHandle domain, Capability capability) {
  std::unique_lock dispatch_lock(dispatch_mutex_);
  if (!Workers::detail::CallbackReservation::drain(dispatch_lock, dispatch_depth_)) return false;
  std::lock_guard lock(mutex_);
  // The declared capability values are contiguous; validate before bit shifts.
  if (!valid(domain) || capability > Capability::message_receive) return false;
  for (std::size_t i = 0; i < domains_.size(); ++i) {
    if (!domains_[i].live) continue;
    auto index = i;
    while (index != none && index != domain.slot_) index = domains_[index].parent;
    if (index == domain.slot_) domains_[i].rights.remove(capability);
  }
  return true;
}

bool DomainTree::is_live(DomainHandle domain) const {
  std::lock_guard lock(mutex_);
  return valid(domain);
}

bool DomainTree::is_worker_live(WorkerHandle worker) const {
  std::lock_guard lock(mutex_);
  return valid(worker);
}

bool DomainTree::owns_worker(DomainHandle domain, WorkerHandle worker) const {
  std::lock_guard lock(mutex_);
  return valid(domain) && valid(worker) &&
         workers_[worker.slot_].domain == domain.slot_;
}

bool DomainTree::message_endpoints_permitted(DomainHandle sender, WorkerHandle worker,
                                             DomainHandle target) const {
  std::lock_guard lock(mutex_);
  return valid(sender) && valid(worker) && workers_[worker.slot_].domain == sender.slot_ &&
         domains_[sender.slot_].rights.contains(Capability::message_send) && valid(target) &&
         (sender == target || domains_[target.slot_].rights.contains(Capability::message_receive));
}

// Match a live worker to its exact live domain, then require an explicit
// logical process-spawn grant. Treat foreign/stale handles as denied.
bool DomainTree::can_spawn_process(DomainHandle domain, WorkerHandle worker) const {
  std::lock_guard lock(mutex_);
  return valid(domain) && valid(worker) &&
         workers_[worker.slot_].domain == domain.slot_ &&
         domains_[domain.slot_].rights.contains(Capability::process_spawn);
}

std::size_t DomainTree::worker_count(DomainHandle domain) const {
  std::lock_guard lock(mutex_);
  if (!valid(domain)) return 0;
  std::size_t count = 0;
  for (const auto& worker : workers_) {
    if (worker.live && worker.domain == domain.slot_) ++count;
  }
  return count;
}

bool DomainTree::is_ancestor(DomainHandle ancestor, DomainHandle descendant) const {
  std::lock_guard lock(mutex_);
  if (!valid(ancestor) || !valid(descendant)) return false;
  auto index = domains_[descendant.slot_].parent;
  while (index != none) {
    if (index == ancestor.slot_) return true;
    index = domains_[index].parent;
  }
  return false;
}

bool DomainTree::stop_subtree(DomainHandle domain) {
  std::unique_lock dispatch_lock(dispatch_mutex_);
  if (!Workers::detail::CallbackReservation::drain(dispatch_lock, dispatch_depth_)) return false;
  std::lock_guard lock(mutex_);
  if (!valid(domain) || domain.slot_ == 0) return false;
  const auto released = domains_[domain.slot_].subtree_usage;
  for (auto i = domains_[domain.slot_].parent; i != none; i = domains_[i].parent) {
    domains_[i].subtree_usage.bytes -= released.bytes;
    domains_[i].subtree_usage.processes -= released.processes;
  }
  // Stop exactly the selected subtree, leaving siblings and their usage intact.
  for (std::size_t i = 1; i < domains_.size(); ++i) {
    if (!domains_[i].live) continue;
    auto index = i;
    while (index != none && index != domain.slot_) index = domains_[index].parent;
    if (index == domain.slot_) {
      domains_[i].live = false;
      domains_[i].own_usage = {};
      domains_[i].subtree_usage = {};
      for (auto& worker : workers_) {
        if (worker.live && worker.domain == i) worker.live = false;
      }
    }
  }
  return true;
}

} // namespace Workers::runtime
