# BlockingQueue

Namespace: `Workers::Queue`

Header: `Workers/queue/mpmc_queue.hpp`

## Synopsis

```cpp
template<class T>
class BlockingQueue {
public:
  void push(T v);
  std::optional<T> pop(std::stop_token st);
  bool try_pop(T& out);
  void notify_all();
  std::size_t size() const;
};
```

## Semantics

- `push()` enqueues an item and wakes one waiting consumer.
- `pop()` blocks until an item is available or the provided stop token is requested.
- `try_pop()` is non-blocking.

## Thread safety

All operations are safe for concurrent producers/consumers.

## See also

- [Queue model](../concepts/queue_model.md)
- [Message](queue_message.md)

## Related internal notes

- [Queue internals](../internal/queue_internals.md)
