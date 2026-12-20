# Thread pool internals

[`thread_pool.cpp`](../../src/worker/thread_pool.cpp) implements fixed lanes with
per-lane queues. The admission path reserves capacity before publication and
releases it when the wrapper retires, not when a higher-level request becomes
ready. Explicit lane/routing-key targets are validated against the pool owner;
strict work cannot be stolen. Priority orders waiting work within a lane;
there is no global preemption. The optional steal path tests eligible work.

Construction starts the lanes and verifies mandatory affinity when requested.
`close()` ends admission and closes the queues; `request_stop()` additionally
requests stop. External `drain()` joins lanes and refuses a call from a lane
of the same pool. Executing code installs thread-local worker context and
contains task and observer exceptions. Do not equate that context ID with a
kernel thread ID or a globally unique pool lane.

The direct Workers facade uses a distinct context lifetime and limits; see
[ThreadPool API](../api/worker_thread_pool.md) and [direct API](../api/workers.md).
