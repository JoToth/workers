#pragma once

#include <Workers/runtime/backend_lifecycle.hpp>
#include <vector>
// The ProcessWorker runtime is optional. Keep this installed header usable
// in a core-only package without pretending the process backend is present.
// Retain the complete historical types when the optional header exists.
#if __has_include(<Workers/process/process_worker.hpp>)
#include <Workers/process/process_worker.hpp>
#else
#include <cstddef>
namespace Workers::process {
using ByteBuffer = std::vector<std::byte>;
struct ProcessSpec;
struct Response;
class ProcessWorker;
} // namespace Workers::process
#endif

#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace Workers::runtime {

// Owns actual thread/process backends. The Supervisor, registry and bridge
// must outlive this adapter. None of these operations attest OS isolation.
class RealBackendIntegration final {
 public:
  using ThreadFactory = std::function<std::thread(std::function<void()>)>;
  RealBackendIntegration(Supervisor& supervisor, ExecutionBindings& bindings,
                         BackendLifecycleBridge& bridge, ThreadFactory factory = {});
  ~RealBackendIntegration();
  RealBackendIntegration(const RealBackendIntegration&) = delete;
  RealBackendIntegration& operator=(const RealBackendIntegration&) = delete;

  [[nodiscard]] bool start_thread(ExecutionHandle context, WorkerHandle worker,
                                  std::function<void()> task);
  [[nodiscard]] bool start_process(ExecutionHandle context, WorkerHandle worker,
                                   const process::ProcessSpec& spec);
  [[nodiscard]] bool wait(ExecutionHandle context);
  [[nodiscard]] bool stop(ExecutionHandle context);
  [[nodiscard]] process::Response request(ExecutionHandle context, process::ByteBuffer payload);

 private:
  struct Instance {
    ExecutionHandle context;
    BackendKind kind;
    std::thread thread;
    std::shared_ptr<process::ProcessWorker> process;
  };
  [[nodiscard]] std::shared_ptr<Instance> find(ExecutionHandle context) const;
  [[nodiscard]] bool admit(ExecutionHandle context, WorkerHandle worker, BackendKind kind);

  Supervisor& supervisor_;
  ExecutionBindings& bindings_;
  BackendLifecycleBridge& bridge_;
  ThreadFactory thread_factory_;
  mutable std::mutex mutex_;
  std::vector<std::shared_ptr<Instance>> instances_;
};

} // namespace Workers::runtime
