#include <Workers/runtime/execution_bindings.hpp>

#include <algorithm>
#include <atomic>

namespace Workers::runtime {
namespace {
std::atomic<std::uint64_t> next_execution_owner{1};
}

bool operator==(const ExecutionHandle& a, const ExecutionHandle& b) {
  return a.owner_ == b.owner_ && a.slot_ == b.slot_ && a.generation_ == b.generation_;
}

ExecutionBindings::ExecutionBindings(Supervisor& supervisor)
    : supervisor_(supervisor), owner_(next_execution_owner.fetch_add(1, std::memory_order_relaxed)) {}

ExecutionBindings::~ExecutionBindings() {
  supervisor_.release_registry(owner_);
}

ExecutionBindings::ContextRecord* ExecutionBindings::find_context(ExecutionHandle context) const {
  if (context.owner_ != owner_ || context.slot_ >= contexts_.size()) return nullptr;
  auto& record = contexts_[context.slot_];
  return record.id == context ? &record : nullptr;
}

void ExecutionBindings::reconcile() const {
  // An external Supervisor stop/fail cannot leave observable live bindings.
  for (auto& context : contexts_) {
    if (context.state == ExecutionState::active &&
        supervisor_.domain_state(context.domain) != DomainLifecycleState::running)
      context.state = ExecutionState::stopped;
  }
  std::erase_if(bindings_, [this](const BindingRecord& binding) {
    const auto* context = find_context(binding.context);
    const bool stale = !context || context->state != ExecutionState::active ||
                       supervisor_.worker_state(binding.worker) != WorkerLifecycleState::running;
    if (stale) supervisor_.release_binding(binding.worker, owner_);
    return stale;
  });
}

std::optional<ExecutionHandle> ExecutionBindings::create_context(DomainHandle domain, ExecutionKind kind) {
  std::lock_guard lock(mutex_);
  reconcile();
  if (supervisor_.domain_state(domain) != DomainLifecycleState::running ||
      !supervisor_.is_domain_live(domain)) return std::nullopt;
  ExecutionHandle handle(owner_, contexts_.size(), 1);
  contexts_.push_back({handle, domain, kind, ExecutionState::active});
  return handle;
}

bool ExecutionBindings::bind_worker(WorkerHandle worker, ExecutionHandle context) {
  std::lock_guard lock(mutex_);
  reconcile();
  auto* target = find_context(context);
  if (!target || target->state != ExecutionState::active ||
      supervisor_.domain_state(target->domain) != DomainLifecycleState::running ||
      supervisor_.worker_state(worker) != WorkerLifecycleState::running) return false;
  if (std::any_of(bindings_.begin(), bindings_.end(), [&](const BindingRecord& b) { return b.worker == worker; }))
    return false;
  // Verify the worker attachment belongs to this exact logical domain.
  if (supervisor_.worker_domain(worker) != target->domain) return false;
  // Claim and admission are serialized by the Supervisor across all registries.
  bindings_.push_back({worker, context});
  if (!supervisor_.claim_binding(worker, target->domain, owner_)) {
    bindings_.pop_back();
    return false;
  }
  return true;
}

bool ExecutionBindings::unbind_worker(WorkerHandle worker) {
  std::lock_guard lock(mutex_);
  reconcile();
  return std::erase_if(bindings_, [&](const BindingRecord& b) {
    if (b.worker == worker) supervisor_.release_binding(worker, owner_);
    return b.worker == worker;
  }) != 0;
}

std::optional<ExecutionHandle> ExecutionBindings::context_of(WorkerHandle worker) const {
  std::lock_guard lock(mutex_);
  reconcile();
  for (const auto& binding : bindings_) if (binding.worker == worker) return binding.context;
  return std::nullopt;
}

std::optional<ExecutionState> ExecutionBindings::context_state(ExecutionHandle context) const {
  std::lock_guard lock(mutex_);
  reconcile();
  if (const auto* record = find_context(context)) return record->state;
  return std::nullopt;
}

std::optional<DomainHandle> ExecutionBindings::context_owner(ExecutionHandle context) const {
  std::lock_guard lock(mutex_);
  reconcile();
  if (const auto* record = find_context(context)) return record->domain;
  return std::nullopt;
}

std::optional<ExecutionKind> ExecutionBindings::context_kind(ExecutionHandle context) const {
  std::lock_guard lock(mutex_);
  reconcile();
  if (const auto* record = find_context(context)) return record->kind;
  return std::nullopt;
}

bool ExecutionBindings::is_os_isolation_verified(ExecutionHandle context) const {
  std::lock_guard lock(mutex_);
  reconcile();
  // No OS enforcement is provisioned or attested by this layer.
  (void)context;
  return false;
}

std::vector<WorkerHandle> ExecutionBindings::bound_workers(ExecutionHandle context) const {
  std::lock_guard lock(mutex_);
  reconcile();
  std::vector<WorkerHandle> result;
  if (!find_context(context)) return result;
  for (const auto& binding : bindings_) if (binding.context == context) result.push_back(binding.worker);
  return result;
}

void ExecutionBindings::terminate(ExecutionHandle context, ExecutionState state) {
  auto* record = find_context(context);
  record->state = state;
  for (const auto& binding : bindings_) {
    if (binding.context == context) {
      if (state == ExecutionState::failed)
        (void)supervisor_.fail_worker(binding.worker, FailureReason::task_failed);
      else
        (void)supervisor_.stop_worker(binding.worker);
    }
  }
  std::erase_if(bindings_, [&](const BindingRecord& binding) {
    if (binding.context == context) supervisor_.release_binding(binding.worker, owner_);
    return binding.context == context;
  });
}

bool ExecutionBindings::stop_context(ExecutionHandle context) {
  std::lock_guard lock(mutex_);
  reconcile();
  const auto* record = find_context(context);
  if (!record || record->state != ExecutionState::active) return false;
  terminate(context, ExecutionState::stopped);
  return true;
}

bool ExecutionBindings::fail_context(ExecutionHandle context, ExecutionFailure failure) {
  std::lock_guard lock(mutex_);
  reconcile();
  const auto* record = find_context(context);
  if (!record || record->state != ExecutionState::active || failure != ExecutionFailure::boundary_lost)
    return false;
  terminate(context, ExecutionState::failed);
  return true;
}

} // namespace Workers::runtime
