# Architecture

Workers is split into a small, low-latency core and optional multinode functionality.

## Core

- **ThreadPool**: fixed-size pool with per-worker queues and optional sticky scheduling.
- **Queues**: mutex-protected, dynamically sized blocking queue. Pool and admission limits are separate.

See:
- [Thread model](concepts/thread_model.md)
- [Queue model](concepts/queue_model.md)
- [ThreadPool API](api/worker_thread_pool.md)
- [BlockingQueue API](api/queue_blocking.md)

## Optional multinode

When `WORKERS_ENABLE_MULTINODE=ON`, the library provides connector factories for:
- `inproc` (always available in multinode mode)
- `tcp` (optional)
- `mqtt` (optional libmosquitto backend)

The connector surface is an abstract base class so you can provide custom transports.

See:
- [Multinode concepts](concepts/multinode.md)
- [Connector API](api/multinode_connector.md)
- [Registry API](api/multinode_registry.md)

## Current optional process and runtime layers

The process runtime owns direct children and supplies bounded correlated IPC;
configured/cooperative/policy workers reuse this lifecycle. The logical runtime
composes domain identities, admission and backend lifetimes. `LinuxIsolation`
and TLS are separate optional enforcement/authentication interfaces. See the
[process API](api/process.md), [runtime integration API](api/runtime.md) and
[operational boundaries](operations.md). These are not a daemon or a complete
sandbox profile.

