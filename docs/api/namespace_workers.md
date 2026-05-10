# API reference

All public headers live under `include/Workers`.

## Namespaces

- `Workers::Queue` — message and queue primitives
- `Workers::Worker` — thread pool and affinity
- `Workers::Multinode` — optional connector abstractions

Start with:
- [ThreadPool](worker_thread_pool.md)
- [BlockingQueue](queue_blocking.md)
- [Message](queue_message.md)

If multinode is enabled:
- [Connector](multinode_connector.md)
- [Registry](multinode_registry.md)
- [Factories](multinode_factories.md)

## API stability

- [Public vs Internal APIs](../public/stability.md)
