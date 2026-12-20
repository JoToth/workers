# Internal architecture

These notes describe the current implementation for contributors, not extension
points or an ABI guarantee. Public contracts are in the [API reference](../api/namespace_workers.md).

- [`src/execution`](../../src/execution/public_api.cpp): direct Workers facade,
  execution service, context admission and backend lifetimes. Public requests
  separate admission status, terminal outcome and physical task retirement.
- [`src/worker`](../../src/worker/thread_pool.cpp): fixed task lanes, priority,
  affinity, admission and shutdown. See [thread pool internals](thread_pool_internals.md).
- [`BlockingQueue`](../../include/Workers/queue/mpmc_queue.hpp): shared queue
  primitive; see [queue internals](queue_internals.md).
- [`src/multinode`](../../src/multinode/connectors_common.cpp): connector factories
  and optional transport backends. See [multinode internals](multinode_internals.md).
- [`src/process`](../../src/process/process_worker.cpp): optional direct-child
  lifecycle, legacy correlated IPC and bounded shutdown/reaping. The
  [process runtime contract](../process_runtime.md) describes the ownership rules.
- [`src/runtime`](../../src/runtime/domain_tree.cpp): logical domains, message
  admission and backend composition; separate policy-based Linux isolation and
  authenticated TLS. The logical layer does not grant physical authority.

Tests exercise production paths and fault contracts under the CMake qualification
driver. Keep externally visible semantics independent of internal representation.
