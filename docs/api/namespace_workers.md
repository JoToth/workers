# API reference

The installed public headers are under `include/Workers`. Choose the required
[build profile](../configuration.md); not all optional implementations exist in
every package. The declarations in each linked header are the authoritative
signature reference; private members and implementation headers are not public
extension points. See [stability and ownership](../public/stability.md).

- [Direct Workers API](workers.md)
- [Queue](queue_blocking.md), [Message](queue_message.md), [ThreadPool](worker_thread_pool.md)
- [Connector](multinode_connector.md), [Registry](multinode_registry.md), [Factories](multinode_factories.md)
- [Process API](process.md), [Historical request/reply](../child_channel.md), [Policy](../process_policy.md), [Restart](restart.md)
- [Runtime integration API](runtime.md), [operations and runtime boundaries](../operations.md)

## Public source header inventory

### Direct API

- [`Workers/Workers.hpp`](../../include/Workers/Workers.hpp)
- [`Workers/cgroup.hpp`](../../include/Workers/cgroup.hpp)
- [`Workers/scheduling.hpp`](../../include/Workers/scheduling.hpp)
- [`Workers/timeout.hpp`](../../include/Workers/timeout.hpp)
- [`Workers/execution/request.hpp`](../../include/Workers/execution/request.hpp)
- [`Workers/execution/types.hpp`](../../include/Workers/execution/types.hpp)
- [`Workers/execution/components.hpp`](../../include/Workers/execution/components.hpp)
- [`Workers/execution/runtime.hpp`](../../include/Workers/execution/runtime.hpp)

### Queue primitives

- [`Workers/queue/message.hpp`](../../include/Workers/queue/message.hpp)
- [`Workers/queue/mpmc_queue.hpp`](../../include/Workers/queue/mpmc_queue.hpp)

### Thread workers and affinity

- [`Workers/worker/affinity.hpp`](../../include/Workers/worker/affinity.hpp)
- [`Workers/worker/thread_pool.hpp`](../../include/Workers/worker/thread_pool.hpp)

### Connector interfaces

- [`Workers/multinode/connector.hpp`](../../include/Workers/multinode/connector.hpp)
- [`Workers/multinode/connectors.hpp`](../../include/Workers/multinode/connectors.hpp)
- [`Workers/multinode/factory.hpp`](../../include/Workers/multinode/factory.hpp)
- [`Workers/multinode/options.hpp`](../../include/Workers/multinode/options.hpp)
- [`Workers/multinode/registry.hpp`](../../include/Workers/multinode/registry.hpp)

### Linux process IPC

- [`Workers/process/configured_process_worker.hpp`](../../include/Workers/process/configured_process_worker.hpp)
- [`Workers/process/cooperative_process_worker.hpp`](../../include/Workers/process/cooperative_process_worker.hpp)
- [`Workers/process/policy_process_worker.hpp`](../../include/Workers/process/policy_process_worker.hpp)
- [`Workers/process/process_pool.hpp`](../../include/Workers/process/process_pool.hpp)
- [`Workers/process/process_worker.hpp`](../../include/Workers/process/process_worker.hpp)

### Runtime, admission and isolation

- [`Workers/runtime/backend_lifecycle.hpp`](../../include/Workers/runtime/backend_lifecycle.hpp)
- [`Workers/runtime/domain_capabilities.hpp`](../../include/Workers/runtime/domain_capabilities.hpp)
- [`Workers/runtime/domain_resources.hpp`](../../include/Workers/runtime/domain_resources.hpp)
- [`Workers/runtime/domain_tree.hpp`](../../include/Workers/runtime/domain_tree.hpp)
- [`Workers/runtime/execution_bindings.hpp`](../../include/Workers/runtime/execution_bindings.hpp)
- [`Workers/runtime/linux_isolation.hpp`](../../include/Workers/runtime/linux_isolation.hpp)
- [`Workers/runtime/message_admission.hpp`](../../include/Workers/runtime/message_admission.hpp)
- [`Workers/runtime/multinode_message_admission.hpp`](../../include/Workers/runtime/multinode_message_admission.hpp)
- [`Workers/runtime/native_cgroup_bootstrap.hpp`](../../include/Workers/runtime/native_cgroup_bootstrap.hpp)
- [`Workers/runtime/native_cgroup_owner_launch.hpp`](../../include/Workers/runtime/native_cgroup_owner_launch.hpp)
- [`Workers/runtime/native_cgroup_owner_server.hpp`](../../include/Workers/runtime/native_cgroup_owner_server.hpp)
- [`Workers/runtime/native_cgroup_owner_socket.hpp`](../../include/Workers/runtime/native_cgroup_owner_socket.hpp)
- [`Workers/runtime/process_message_admission.hpp`](../../include/Workers/runtime/process_message_admission.hpp)
- [`Workers/runtime/process_pool_admission.hpp`](../../include/Workers/runtime/process_pool_admission.hpp)
- [`Workers/runtime/process_pool_domain_lifecycle.hpp`](../../include/Workers/runtime/process_pool_domain_lifecycle.hpp)
- [`Workers/runtime/process_pool_supervisor.hpp`](../../include/Workers/runtime/process_pool_supervisor.hpp)
- [`Workers/runtime/real_backend_integration.hpp`](../../include/Workers/runtime/real_backend_integration.hpp)
- [`Workers/runtime/supervisor.hpp`](../../include/Workers/runtime/supervisor.hpp)
- [`Workers/runtime/tls_authenticated_channel.hpp`](../../include/Workers/runtime/tls_authenticated_channel.hpp)

### Build/documentation support

- [`Workers/config.hpp`](../../include/Workers/config.hpp)
- [`Workers/doxygen_groups.hpp`](../../include/Workers/doxygen_groups.hpp)
- [`Workers/export.hpp`](../../include/Workers/export.hpp)
