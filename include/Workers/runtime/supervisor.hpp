#pragma once

#include <Workers/runtime/domain_tree.hpp>

#include <cstdint>
#include <mutex>
#include <optional>
#include <vector>

namespace Workers::runtime {

// Logical lifecycle only. A Supervisor does not create threads, processes,
// isolation boundaries, or OS sandbox policies.
enum class DomainLifecycleState { created, running, stopped, failed };
enum class WorkerLifecycleState { created, running, stopped, failed };
enum class FailureReason { task_failed, execution_boundary_lost };
enum class LifecycleEventKind { domain_started, domain_stopped, domain_failed,
                                worker_started, worker_stopped, worker_failed };

struct LifecycleEvent {
  LifecycleEventKind kind;
  DomainHandle domain;
  std::optional<WorkerHandle> worker;
};

class Supervisor final {
  friend class ExecutionBindings;
  friend class LinuxIsolation;
 public:
  Supervisor();
  explicit Supervisor(ResourceLimits host_limits);
  Supervisor(const Supervisor&) = delete;
  Supervisor& operator=(const Supervisor&) = delete;

  [[nodiscard]] DomainHandle root() const;
  [[nodiscard]] std::optional<DomainHandle> create_domain(DomainHandle parent, CapabilitySet grant);
  [[nodiscard]] std::optional<WorkerHandle> attach_worker(DomainHandle domain);
  [[nodiscard]] bool start_domain(DomainHandle domain);
  [[nodiscard]] bool start_worker(WorkerHandle worker);
  [[nodiscard]] bool stop_worker(WorkerHandle worker);
  [[nodiscard]] bool stop_domain(DomainHandle domain);
  [[nodiscard]] bool fail_worker(WorkerHandle worker, FailureReason reason);
  [[nodiscard]] bool fail_domain(DomainHandle domain, FailureReason reason);
  [[nodiscard]] std::optional<DomainLifecycleState> domain_state(DomainHandle domain) const;
  [[nodiscard]] std::optional<WorkerLifecycleState> worker_state(WorkerHandle worker) const;
  [[nodiscard]] bool is_domain_live(DomainHandle domain) const;
  [[nodiscard]] bool is_worker_live(WorkerHandle worker) const;
  [[nodiscard]] std::optional<DomainHandle> worker_domain(WorkerHandle worker) const;
  [[nodiscard]] std::vector<LifecycleEvent> lifecycle_events() const;
  [[nodiscard]] std::optional<ResourceAmounts> resource_usage(DomainHandle domain) const;

 private:
  struct DomainRecord { DomainHandle id; std::optional<DomainHandle> parent; DomainLifecycleState state; };
  struct WorkerRecord { WorkerHandle id; DomainHandle domain; WorkerLifecycleState state; };
  struct BindingClaim { WorkerHandle worker; std::uint64_t registry; };
  [[nodiscard]] bool claim_binding(WorkerHandle worker, DomainHandle domain, std::uint64_t registry);
  void release_binding(WorkerHandle worker, std::uint64_t registry);
  void release_registry(std::uint64_t registry);
  [[nodiscard]] DomainRecord* domain_record(DomainHandle id);
  [[nodiscard]] const DomainRecord* domain_record(DomainHandle id) const;
  [[nodiscard]] WorkerRecord* worker_record(WorkerHandle id);
  [[nodiscard]] const WorkerRecord* worker_record(WorkerHandle id) const;
  void terminate_subtree(DomainHandle id, DomainLifecycleState terminal);

  mutable std::mutex mutex_;
  DomainTree tree_;
  std::vector<DomainRecord> domains_;
  std::vector<WorkerRecord> workers_;
  std::vector<BindingClaim> binding_claims_;
  std::vector<LifecycleEvent> events_;
};

} // namespace Workers::runtime
