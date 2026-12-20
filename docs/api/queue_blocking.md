# BlockingQueue

Namespace: `Workers::Queue`. Header: [`Workers/queue/mpmc_queue.hpp`](../../include/Workers/queue/mpmc_queue.hpp).

## Synopsis

```cpp
enum class PopResult { ok, closed, stopped };

template<class T>
class BlockingQueue {
public:
  bool push(T v);
  template<class Compare> bool push_ordered(T v, Compare before);
  PopResult pop(std::stop_token st, T& out);
  bool try_pop(T& out);
  template<class Predicate> bool try_pop_if(T& out, Predicate&& eligible);
  void close();
  void notify_all();
  std::size_t size() const;
};
```

`MpmcQueue<T>` is an alias for `BlockingQueue<T>`.

## Semantics

- `push()` enqueues and wakes one consumer, returning false if closed.
- `pop()` blocks until an item, closure or a stop request. A stop request wins;
  otherwise queued items can still be drained after closure. Only `ok` assigns
  the output. Empty closed queues return `closed`.
- `try_pop()` returns false when empty; `try_pop_if()` also tests the front
  item without removing it if the predicate rejects it.
- `push_ordered()` performs stable ordered insertion into an already ordered
  queue. The comparator must define a strict weak ordering. Comparators and
  predicates run under the queue lock: they must not block or reenter it.
- `close()` rejects future pushes and wakes all consumers. `notify_all()` only
  wakes consumers; it does not close the queue. `size()` is a snapshot.

Operations synchronize concurrent producers and consumers; the caller must
coordinate object lifetime. Storage is dynamically allocated and not bounded.
See [queue internals](../internal/queue_internals.md) and [Message](queue_message.md).
