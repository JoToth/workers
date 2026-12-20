#pragma once

#include <Workers/runtime/supervisor.hpp>

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <vector>

namespace Workers::runtime {

// Logical execution-context intent: neither kind provisions a backend or
// establishes an OS isolation or security boundary.
enum class ExecutionKind { trusted_in_process, externally_managed_process };
enum class ExecutionState { active, stopped, failed };
enum class ExecutionFailure { boundary_lost };

class ExecutionHandle {
 public:
  friend bool operator==(const ExecutionHandle&, const ExecutionHandle&);
 private:
  friend class ExecutionBindings;
  ExecutionHandle(std::uint64_t owner, std::size_t slot, std::uint64_t generation)
      : owner_(owner), slot_(slot), generation_(generation) {}
  std::uint64_t owner_;
  std::size_t slot_;
  std::uint64_t generation_;
};

// Records logical membership only. Invariant: at most one active context per
// worker; no cross-domain admission. A Supervisor must outlive its bindings.
class ExecutionBindings final {
 public:
  explicit ExecutionBindings(Supervisor& supervisor);
  ~ExecutionBindings();
  ExecutionBindings(const ExecutionBindings&) = delete;
  ExecutionBindings& operator=(const ExecutionBindings&) = delete;

  [[nodiscard]] std::optional<ExecutionHandle> create_context(DomainHandle domain, ExecutionKind kind);
  [[nodiscard]] bool bind_worker(WorkerHandle worker, ExecutionHandle context);
  [[nodiscard]] bool unbind_worker(WorkerHandle worker);
  [[nodiscard]] std::optional<ExecutionHandle> context_of(WorkerHandle worker) const;
  [[nodiscard]] std::optional<ExecutionState> context_state(ExecutionHandle context) const;
  [[nodiscard]] std::optional<DomainHandle> context_owner(ExecutionHandle context) const;
  [[nodiscard]] std::optional<ExecutionKind> context_kind(ExecutionHandle context) const;
  [[nodiscard]] bool is_os_isolation_verified(ExecutionHandle context) const;
  [[nodiscard]] std::vector<WorkerHandle> bound_workers(ExecutionHandle context) const;
  [[nodiscard]] bool stop_context(ExecutionHandle context);
  [[nodiscard]] bool fail_context(ExecutionHandle context, ExecutionFailure failure);

 private:
  struct ContextRecord { ExecutionHandle id; DomainHandle domain; ExecutionKind kind; ExecutionState state; };
  struct BindingRecord { WorkerHandle worker; ExecutionHandle context; };
  [[nodiscard]] ContextRecord* find_context(ExecutionHandle context) const;
  void reconcile() const;
  void terminate(ExecutionHandle context, ExecutionState state);

  Supervisor& supervisor_;
  const std::uint64_t owner_;
  mutable std::mutex mutex_;
  mutable std::vector<ContextRecord> contexts_;
  mutable std::vector<BindingRecord> bindings_;
};

} // namespace Workers::runtime
