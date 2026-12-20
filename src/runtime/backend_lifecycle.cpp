#include <Workers/runtime/backend_lifecycle.hpp>

#include <algorithm>

namespace Workers::runtime {

BackendLifecycleBridge::BackendLifecycleBridge(Supervisor& supervisor, ExecutionBindings& bindings)
    : supervisor_(supervisor), bindings_(bindings) {}

BackendLifecycleBridge::Record* BackendLifecycleBridge::lookup(ExecutionHandle context) {
  auto it = std::find_if(records_.begin(), records_.end(), [&](const Record& record) {
    return record.context == context;
  });
  return it == records_.end() ? nullptr : &*it;
}

const BackendLifecycleBridge::Record* BackendLifecycleBridge::lookup(ExecutionHandle context) const {
  auto it = std::find_if(records_.begin(), records_.end(), [&](const Record& record) {
    return record.context == context;
  });
  return it == records_.end() ? nullptr : &*it;
}

bool BackendLifecycleBridge::active(ExecutionHandle context) const {
  const auto owner = bindings_.context_owner(context);
  return owner.has_value() && bindings_.context_state(context) == ExecutionState::active &&
         supervisor_.domain_state(*owner) == DomainLifecycleState::running;
}

bool BackendLifecycleBridge::attach_context(ExecutionHandle context, BackendKind kind) {
  std::lock_guard lock(mutex_);
  if (lookup(context) || !active(context)) return false;
  const auto intent = bindings_.context_kind(context);
  if (!intent ||
      (*intent == ExecutionKind::trusted_in_process && kind != BackendKind::in_process_thread) ||
      (*intent == ExecutionKind::externally_managed_process && kind != BackendKind::linux_process_worker))
    return false;
  records_.push_back({context, kind, BackendState::registered});
  return true;
}

std::optional<BackendState> BackendLifecycleBridge::backend_state(ExecutionHandle context) const {
  std::lock_guard lock(mutex_);
  if (const auto* record = lookup(context)) return record->state;
  return std::nullopt;
}

bool BackendLifecycleBridge::report_started(ExecutionHandle context) {
  std::lock_guard lock(mutex_);
  auto* record = lookup(context);
  if (!record || record->state != BackendState::registered || !active(context)) return false;
  record->state = BackendState::running;
  return true;
}

bool BackendLifecycleBridge::report_start_failed(ExecutionHandle context) {
  std::lock_guard lock(mutex_);
  auto* record = lookup(context);
  if (!record || record->state != BackendState::registered || !active(context)) return false;
  if (!bindings_.fail_context(context, ExecutionFailure::boundary_lost)) return false;
  record->state = BackendState::failed;
  return true;
}

bool BackendLifecycleBridge::report_worker_failed(WorkerHandle worker) {
  std::lock_guard lock(mutex_);
  const auto context = bindings_.context_of(worker);
  if (!context || !lookup(*context) || lookup(*context)->state != BackendState::running ||
      !active(*context) || supervisor_.worker_state(worker) != WorkerLifecycleState::running)
    return false;
  return supervisor_.fail_worker(worker, FailureReason::task_failed);
}

bool BackendLifecycleBridge::report_boundary_lost(ExecutionHandle context) {
  std::lock_guard lock(mutex_);
  auto* record = lookup(context);
  if (!record || record->state != BackendState::running || !active(context)) return false;
  if (!bindings_.fail_context(context, ExecutionFailure::boundary_lost)) return false;
  record->state = BackendState::failed;
  return true;
}

bool BackendLifecycleBridge::report_stopped(ExecutionHandle context) {
  std::lock_guard lock(mutex_);
  auto* record = lookup(context);
  if (!record || record->state != BackendState::running || !active(context)) return false;
  if (!bindings_.stop_context(context)) return false;
  record->state = BackendState::stopped;
  return true;
}

} // namespace Workers::runtime
