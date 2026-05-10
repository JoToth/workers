# Queue model

Workers currently provides a blocking, dynamically sized queue (`BlockingQueue<T>`).

Properties:
- **MPMC** (multi-producer, multi-consumer)
- **Blocking pop** using a condition variable
- Supports cancellation via `std::stop_token`

Planned/optional strategies:
- **Bounded lock-free MPMC** ring buffer for the lowest latency hot paths
- Optional overflow to blocking queue for burst handling

See:
- [BlockingQueue API](../api/queue_blocking.md)
- [Message API](../api/queue_message.md)
