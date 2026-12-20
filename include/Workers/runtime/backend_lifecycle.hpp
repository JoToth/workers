#pragma once

#include <Workers/runtime/execution_bindings.hpp>

#include <mutex>
#include <optional>
#include <vector>

namespace Workers::runtime {

// Observations supplied by an execution-backend adapter. No thread/process is
// launched here and a successful READY is not an OS isolation attestation.
enum class BackendKind { in_process_thread, linux_process_worker };
enum class BackendState { registered, running, stopped, failed };

// The Supervisor and ExecutionBindings objects must outlive this bridge.
// All backend observations are serialized; terminal states cannot be revived.
class BackendLifecycleBridge final {
 public:
  BackendLifecycleBridge(Supervisor& supervisor, ExecutionBindings& bindings);
  BackendLifecycleBridge(const BackendLifecycleBridge&) = delete;
  BackendLifecycleBridge& operator=(const BackendLifecycleBridge&) = delete;

  [[nodiscard]] bool attach_context(ExecutionHandle context, BackendKind kind);
  [[nodiscard]] std::optional<BackendState> backend_state(ExecutionHandle context) const;
  [[nodiscard]] bool report_started(ExecutionHandle context);
  [[nodiscard]] bool report_start_failed(ExecutionHandle context);
  [[nodiscard]] bool report_worker_failed(WorkerHandle worker);
  [[nodiscard]] bool report_boundary_lost(ExecutionHandle context);
  [[nodiscard]] bool report_stopped(ExecutionHandle context);

 private:
  struct Record { ExecutionHandle context; BackendKind kind; BackendState state; };
  [[nodiscard]] Record* lookup(ExecutionHandle context);
  [[nodiscard]] const Record* lookup(ExecutionHandle context) const;
  [[nodiscard]] bool active(ExecutionHandle context) const;

  Supervisor& supervisor_;
  ExecutionBindings& bindings_;
  mutable std::mutex mutex_;
  std::vector<Record> records_;
};

} // namespace Workers::runtime
