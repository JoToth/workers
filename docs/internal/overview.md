# Internal Overview

This section explains *how Workers is built*.

> These pages are meant for contributors and advanced users. They describe implementation choices and trade-offs.

## Where to look

- `src/worker/*` — thread pool implementation
- `src/multinode/*` — built-in connectors and registry wiring
- `include/Workers/*` — public headers (stable surface)

## Internal invariants

Workers is performance oriented. These invariants matter:

1. **No unbounded blocking in tests**  
   The test runner includes a watchdog and individual tests use timeouts for async operations.

2. **Stop semantics are explicit**  
   `std::stop_token` is used to request shutdown. Blocking waits must always include a stop predicate.

3. **Locality is a first-class goal**  
   Per-worker queues + optional thread pinning allow cache-friendly execution.

See also:
- [ThreadPool internals](thread_pool_internals.md)
- [Queue internals](queue_internals.md)
- [Connector internals](multinode_internals.md)
