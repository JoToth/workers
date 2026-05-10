# Recipe: Sticky scheduling by topic

If you want cache locality per message stream, map a key to a stable worker id.

```cpp
std::size_t worker = std::hash<std::string>{}(msg.topic) % pool.worker_count();
if (auto h = pool.try_get_worker(worker)) pool.submit_to(*h, [m = msg] {
  // process message m on a stable worker
});
```

This is especially effective when:
- workers are pinned to CPUs
- per-topic working sets fit in cache

See:
- [Thread model](../concepts/thread_model.md)
- [ThreadPool API](../api/worker_thread_pool.md)
