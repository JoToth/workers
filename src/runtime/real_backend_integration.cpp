#include <Workers/runtime/real_backend_integration.hpp>
#include <Workers/process/process_worker.hpp>

#include <algorithm>
#include <chrono>
#include <thread>
#include <utility>

namespace Workers::runtime {

#if defined(WORKERS_ISOLATION_COVERAGE_PROBES)
namespace { thread_local bool g_reject_next_process_ready = false; }
// Coverage-only seam: model an observed backend that becomes invalid after
// successful OS startup but before reporting READY to the lifecycle bridge.
extern "C" __attribute__((visibility("default")))
void workers_real_backend_coverage_reject_next_ready() {
  g_reject_next_process_ready = true;
}
#endif

RealBackendIntegration::RealBackendIntegration(Supervisor& s, ExecutionBindings& b,
                                               BackendLifecycleBridge& bridge, ThreadFactory factory)
    : supervisor_(s), bindings_(b), bridge_(bridge),
      thread_factory_(factory ? std::move(factory) : ThreadFactory{[](std::function<void()> task) {
        return std::thread(std::move(task));
      }}) {}

RealBackendIntegration::~RealBackendIntegration() {
  // Never destroy a joinable thread or leave an owned child process running.
  std::lock_guard lock(mutex_);
  for (auto& instance : instances_) {
    if (instance->process) (void)instance->process->shutdown();
    if (instance->thread.joinable()) instance->thread.join();
  }
}

std::shared_ptr<RealBackendIntegration::Instance> RealBackendIntegration::find(
    ExecutionHandle context) const {
  auto it = std::find_if(instances_.begin(), instances_.end(), [&](const auto& instance) {
    return instance->context == context;
  });
  return it == instances_.end() ? nullptr : *it;
}

bool RealBackendIntegration::admit(ExecutionHandle context, WorkerHandle worker,
                                   BackendKind kind) {
  if (find(context)) return false;
  const auto intent = bindings_.context_kind(context);
  if (!intent ||
      (kind == BackendKind::in_process_thread && *intent != ExecutionKind::trusted_in_process) ||
      (kind == BackendKind::linux_process_worker && *intent != ExecutionKind::externally_managed_process))
    return false;
  if (!bindings_.bind_worker(worker, context)) return false;
  if (!bridge_.attach_context(context, kind)) {
    (void)bindings_.unbind_worker(worker);
    return false;
  }
  return true;
}

bool RealBackendIntegration::start_thread(ExecutionHandle context, WorkerHandle worker,
                                          std::function<void()> task) {
  std::lock_guard lock(mutex_);
  if (!admit(context, worker, BackendKind::in_process_thread)) return false;
  auto instance = std::make_shared<Instance>(Instance{context, BackendKind::in_process_thread, {}, {}});
  try {
    instance->thread = thread_factory_([this, context, worker, task = std::move(task)] {
      if (!bridge_.report_started(context)) return;
      try {
        task();
        (void)bridge_.report_stopped(context);
      } catch (...) {
        (void)bridge_.report_worker_failed(worker);
      }
    });
    instances_.push_back(std::move(instance));
    return true;
  } catch (...) {
    (void)bridge_.report_start_failed(context);
    return false;
  }
}

bool RealBackendIntegration::start_process(ExecutionHandle context, WorkerHandle worker,
                                           const process::ProcessSpec& spec) {
  std::lock_guard lock(mutex_);
  if (!admit(context, worker, BackendKind::linux_process_worker)) return false;
  auto instance = std::make_shared<Instance>(Instance{context, BackendKind::linux_process_worker, {},
                                                       std::make_shared<process::ProcessWorker>(spec)});
  const auto status = instance->process->start();
  if (!status) {
    (void)bridge_.report_start_failed(context);
    return false;
  }
#if defined(WORKERS_ISOLATION_COVERAGE_PROBES)
  if (g_reject_next_process_ready) {
    g_reject_next_process_ready = false;
    (void)bridge_.report_start_failed(context);
  }
#endif
  if (!bridge_.report_started(context)) {
    (void)instance->process->shutdown();
    return false;
  }
  instances_.push_back(std::move(instance));
  return true;
}

bool RealBackendIntegration::wait(ExecutionHandle context) {
  std::shared_ptr<Instance> instance;
  {
    std::lock_guard lock(mutex_);
    instance = find(context);
  }
  if (!instance) return false;
  if (instance->kind == BackendKind::in_process_thread) {
    if (instance->thread.joinable()) instance->thread.join();
    return true;
  }
  // ProcessWorker exposes exit observation through state(). Exit is not a
  // READY or sandbox attestation. Bound the wait, never block indefinitely.
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (std::chrono::steady_clock::now() < deadline) {
    const auto state = instance->process->state();
    if (state != process::State::running && state != process::State::starting) {
      (void)bridge_.report_boundary_lost(context);
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  return false;
}

bool RealBackendIntegration::stop(ExecutionHandle context) {
  std::shared_ptr<Instance> instance;
  {
    std::lock_guard lock(mutex_);
    instance = find(context);
  }
  if (!instance || bridge_.backend_state(context) != BackendState::running) return false;
  if (instance->process) (void)instance->process->shutdown();
  if (instance->thread.joinable()) instance->thread.join();
  return bridge_.report_stopped(context);
}

process::Response RealBackendIntegration::request(ExecutionHandle context,
                                                   process::ByteBuffer payload) {
  std::shared_ptr<Instance> instance;
  {
    std::lock_guard lock(mutex_);
    instance = find(context);
  }
  if (!instance || !instance->process || bridge_.backend_state(context) != BackendState::running)
    return {{process::ErrorCode::invalid_configuration, "no running process backend"}, 0, {}};
  return instance->process->request(payload);
}

} // namespace Workers::runtime
