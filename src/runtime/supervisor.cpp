#include <Workers/runtime/supervisor.hpp>

#include <algorithm>

namespace Workers::runtime {

// All registries for this Supervisor compete for this single admission ledger.
// Registry locks are always acquired before the Supervisor lock; Supervisor
// lifecycle code never calls back into an ExecutionBindings instance.
bool Supervisor::claim_binding(WorkerHandle worker, DomainHandle domain, std::uint64_t registry) {
  std::lock_guard lock(mutex_);
  const auto* w = worker_record(worker);
  const auto* d = domain_record(domain);
  if (!w || w->state != WorkerLifecycleState::running || w->domain != domain ||
      !tree_.is_worker_live(worker) || !d || d->state != DomainLifecycleState::running ||
      !tree_.is_live(domain)) return false;
  if (std::any_of(binding_claims_.begin(), binding_claims_.end(),
                  [&](const BindingClaim& claim) { return claim.worker == worker; })) return false;
  binding_claims_.push_back({worker, registry});
  return true;
}

void Supervisor::release_binding(WorkerHandle worker, std::uint64_t registry) {
  std::lock_guard lock(mutex_);
  std::erase_if(binding_claims_, [&](const BindingClaim& claim) {
    return claim.worker == worker && claim.registry == registry;
  });
}

void Supervisor::release_registry(std::uint64_t registry) {
  std::lock_guard lock(mutex_);
  std::erase_if(binding_claims_, [&](const BindingClaim& claim) {
    return claim.registry == registry;
  });
}

Supervisor::Supervisor() : Supervisor(ResourceLimits{}) {}

Supervisor::Supervisor(ResourceLimits host_limits) : tree_(host_limits) {
  domains_.push_back({tree_.root(), std::nullopt, DomainLifecycleState::running});
}

DomainHandle Supervisor::root() const { return tree_.root(); }

Supervisor::DomainRecord* Supervisor::domain_record(DomainHandle id) {
  for (auto& item : domains_) if (item.id == id) return &item;
  return nullptr;
}

const Supervisor::DomainRecord* Supervisor::domain_record(DomainHandle id) const {
  for (const auto& item : domains_) if (item.id == id) return &item;
  return nullptr;
}

Supervisor::WorkerRecord* Supervisor::worker_record(WorkerHandle id) {
  for (auto& item : workers_) if (item.id == id) return &item;
  return nullptr;
}

const Supervisor::WorkerRecord* Supervisor::worker_record(WorkerHandle id) const {
  for (const auto& item : workers_) if (item.id == id) return &item;
  return nullptr;
}

std::optional<DomainHandle> Supervisor::create_domain(DomainHandle parent, CapabilitySet grant) {
  std::lock_guard lock(mutex_);
  const auto* parent_record = domain_record(parent);
  if (!parent_record || (parent_record->state != DomainLifecycleState::running && parent_record->state != DomainLifecycleState::created) || !tree_.is_live(parent))
    return std::nullopt;
  const auto child = tree_.create_child(parent, grant);
  if (child) domains_.push_back({*child, parent, DomainLifecycleState::created});
  return child;
}

std::optional<WorkerHandle> Supervisor::attach_worker(DomainHandle domain) {
  std::lock_guard lock(mutex_);
  const auto* record = domain_record(domain);
  if (!record || record->state != DomainLifecycleState::running || !tree_.is_live(domain))
    return std::nullopt;
  const auto worker = tree_.attach_worker(domain);
  if (worker) workers_.push_back({*worker, domain, WorkerLifecycleState::created});
  return worker;
}

bool Supervisor::start_domain(DomainHandle domain) {
  std::lock_guard lock(mutex_);
  auto* record = domain_record(domain);
  if (!record || record->state != DomainLifecycleState::created || !tree_.is_live(domain)) return false;
  const auto* parent = domain_record(*record->parent);
  if (!parent || parent->state != DomainLifecycleState::running) return false;
  record->state = DomainLifecycleState::running;
  events_.push_back({LifecycleEventKind::domain_started, domain, std::nullopt});
  return true;
}

bool Supervisor::start_worker(WorkerHandle worker) {
  std::lock_guard lock(mutex_);
  auto* record = worker_record(worker);
  if (!record || record->state != WorkerLifecycleState::created || !tree_.is_worker_live(worker)) return false;
  const auto* domain = domain_record(record->domain);
  if (!domain || domain->state != DomainLifecycleState::running) return false;
  record->state = WorkerLifecycleState::running;
  events_.push_back({LifecycleEventKind::worker_started, record->domain, worker});
  return true;
}

bool Supervisor::stop_worker(WorkerHandle worker) {
  std::lock_guard lock(mutex_);
  auto* record = worker_record(worker);
  if (!record || (record->state != WorkerLifecycleState::created &&
                  record->state != WorkerLifecycleState::running) || !tree_.is_worker_live(worker)) return false;
  std::erase_if(binding_claims_, [&](const BindingClaim& claim) { return claim.worker == worker; });
  record->state = WorkerLifecycleState::stopped;
  events_.push_back({LifecycleEventKind::worker_stopped, record->domain, worker});
  return true;
}

bool Supervisor::fail_worker(WorkerHandle worker, FailureReason reason) {
  std::lock_guard lock(mutex_);
  auto* record = worker_record(worker);
  if (!record || (record->state != WorkerLifecycleState::created &&
                  record->state != WorkerLifecycleState::running) || !tree_.is_worker_live(worker)) return false;
  (void)reason; // Logical worker failure does not propagate across its shared domain.
  std::erase_if(binding_claims_, [&](const BindingClaim& claim) { return claim.worker == worker; });
  record->state = WorkerLifecycleState::failed;
  events_.push_back({LifecycleEventKind::worker_failed, record->domain, worker});
  return true;
}

void Supervisor::terminate_subtree(DomainHandle id, DomainLifecycleState terminal) {
  // Postorder: every child's terminal event precedes the parent's.
  for (std::size_t i = 0, count = domains_.size(); i < count; ++i) {
    if (domains_[i].parent && *domains_[i].parent == id &&
        (domains_[i].state == DomainLifecycleState::created || domains_[i].state == DomainLifecycleState::running))
      terminate_subtree(domains_[i].id, terminal);
  }
  for (auto& worker : workers_) {
    if (worker.domain == id && (worker.state == WorkerLifecycleState::created ||
                                 worker.state == WorkerLifecycleState::running)) {
      std::erase_if(binding_claims_, [&](const BindingClaim& claim) { return claim.worker == worker.id; });
      worker.state = terminal == DomainLifecycleState::failed ? WorkerLifecycleState::failed
                                                              : WorkerLifecycleState::stopped;
      events_.push_back({terminal == DomainLifecycleState::failed ? LifecycleEventKind::worker_failed
                                                                   : LifecycleEventKind::worker_stopped,
                         id, worker.id});
    }
  }
  auto* record = domain_record(id);
  record->state = terminal;
  events_.push_back({terminal == DomainLifecycleState::failed ? LifecycleEventKind::domain_failed
                                                              : LifecycleEventKind::domain_stopped,
                     id, std::nullopt});
}

bool Supervisor::stop_domain(DomainHandle domain) {
  std::lock_guard lock(mutex_);
  auto* record = domain_record(domain);
  if (!record || !record->parent || !tree_.is_live(domain) ||
      (record->state != DomainLifecycleState::created && record->state != DomainLifecycleState::running)) return false;
  terminate_subtree(domain, DomainLifecycleState::stopped);
  return tree_.stop_subtree(domain);
}

bool Supervisor::fail_domain(DomainHandle domain, FailureReason reason) {
  std::lock_guard lock(mutex_);
  auto* record = domain_record(domain);
  if (!record || !record->parent || !tree_.is_live(domain) ||
      (record->state != DomainLifecycleState::created && record->state != DomainLifecycleState::running) ||
      reason != FailureReason::execution_boundary_lost) return false;
  terminate_subtree(domain, DomainLifecycleState::failed);
  return tree_.stop_subtree(domain);
}

std::optional<DomainLifecycleState> Supervisor::domain_state(DomainHandle domain) const {
  std::lock_guard lock(mutex_);
  if (const auto* record = domain_record(domain)) return record->state;
  return std::nullopt;
}

std::optional<WorkerLifecycleState> Supervisor::worker_state(WorkerHandle worker) const {
  std::lock_guard lock(mutex_);
  if (const auto* record = worker_record(worker)) return record->state;
  return std::nullopt;
}

bool Supervisor::is_domain_live(DomainHandle domain) const {
  std::lock_guard lock(mutex_);
  const auto* record = domain_record(domain);
  return record && (record->state == DomainLifecycleState::created ||
                    record->state == DomainLifecycleState::running) && tree_.is_live(domain);
}

bool Supervisor::is_worker_live(WorkerHandle worker) const {
  std::lock_guard lock(mutex_);
  const auto* record = worker_record(worker);
  return record && (record->state == WorkerLifecycleState::created ||
                    record->state == WorkerLifecycleState::running) && tree_.is_worker_live(worker);
}

std::optional<DomainHandle> Supervisor::worker_domain(WorkerHandle worker) const {
  std::lock_guard lock(mutex_);
  if (const auto* record = worker_record(worker)) return record->domain;
  return std::nullopt;
}

std::vector<LifecycleEvent> Supervisor::lifecycle_events() const {
  std::lock_guard lock(mutex_);
  return events_;
}

std::optional<ResourceAmounts> Supervisor::resource_usage(DomainHandle domain) const {
  std::lock_guard lock(mutex_);
  const auto* record = domain_record(domain);
  if (!record || (record->state != DomainLifecycleState::created &&
                  record->state != DomainLifecycleState::running)) return std::nullopt;
  return tree_.resource_usage(domain);
}

} // namespace Workers::runtime
