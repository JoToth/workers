# Queue internals

Workers currently ships a blocking, dynamically sized queue used in tests and as the default worker queue.

## Why blocking + dynamic?

- Simple semantics and correctness
- Useful for control-plane and bursty workloads
- Easy shutdown using condition variables + stop tokens

## Low latency strategy

For ultra-low latency, a bounded lock-free MPMC ring buffer is a common next step.

Workers intentionally keeps the design open:
- Add a lock-free queue as an alternative strategy
- Optionally add an overflow queue for bursts

See:
- [Queue model](../concepts/queue_model.md)
- [BlockingQueue API](../api/queue_blocking.md)
