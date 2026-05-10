# Architecture

Workers is split into a small, low-latency core and optional multinode functionality.

## Core

- **ThreadPool**: fixed-size pool with per-worker queues and optional sticky scheduling.
- **Queues**: blocking, dynamically sized queue (default). A lock-free bounded queue can be added as an alternative strategy.

See:
- [Thread model](concepts/thread_model.md)
- [Queue model](concepts/queue_model.md)
- [ThreadPool API](api/worker_thread_pool.md)
- [BlockingQueue API](api/queue_blocking.md)

## Optional multinode

When `WORKERS_ENABLE_MULTINODE=ON`, the library provides connector factories for:
- `inproc` (always available in multinode mode)
- `tcp` (optional)
- `mqtt` (optional integration point; requires external backend)

The connector surface is an abstract base class so you can provide custom transports.

See:
- [Multinode concepts](concepts/multinode.md)
- [Connector API](api/multinode_connector.md)
- [Registry API](api/multinode_registry.md)
