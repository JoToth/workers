# Queue internals

[`mpmc_queue.hpp`](../../include/Workers/queue/mpmc_queue.hpp) stores a `std::deque<T>`
behind a mutex, a condition variable and an atomic closed flag. Push and close
serialize against each other. Push rejects a closed queue before inserting;
success wakes one consumer. Close wakes all consumers. `pop()` waits in a
one-millisecond timed loop to observe a `std::stop_token`, checks stop first,
then consumes the front element or reports closure. This polling is not a
hard real-time guarantee.

`push_ordered()` uses `upper_bound` for stable insertion into an already
ordered sequence. `try_pop_if()` tests only the front under the mutex. Neither
callback may reenter the queue or block. No lock-free algorithm or fixed memory
capacity is implied. ThreadPool applies its separate outstanding-task limit.

See the [public queue contract](../api/queue_blocking.md).
