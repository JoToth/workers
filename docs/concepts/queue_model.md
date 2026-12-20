# Queue model

`Workers::Queue::BlockingQueue<T>` is a dynamically allocated MPMC queue with
mutex-protected storage and blocking, stop-aware pop. Closing the queue wakes
consumers and refuses future pushes; already queued elements can be drained.
It is neither lock-free nor bounded. Thread pool admission and runtime message
queues provide their own limits; a limit on outstanding tasks or logical bytes
is not an overall memory limit.

See the [BlockingQueue API](../api/queue_blocking.md), [Message](../api/queue_message.md)
and [queue internals](../internal/queue_internals.md).
