# Process-group message queue example (Linux)

[`examples/process_group_message_queue.cpp`](../examples/process_group_message_queue.cpp)
illustrates how independent execution and messaging capabilities can be composed.
Four autonomous process bodies receive jobs from the same POSIX named message
queue and send results to a second queue. Each squares an integer. The producer
and collector run in the parent. There is no per-worker addressing: each receive
removes one message from the common queue. The parent verifies every job ID is
received exactly once in this successful, fault-free run, checks the arithmetic,
and requires results from four distinct child PIDs. It also checks aggregate
body completion, stop, remove and service shutdown.

```cpp
auto group = Workers::create_worker(
    {.placement = Workers::Placement::process_group, .processes = 4},
    consumer_body, input, output, jobs_per_consumer);
```

The body opens the named queues itself; it does not depend on inherited open
file descriptors. Both queue names and the processing quota are ordinary body
arguments. There is no Workers-specific child channel, operation registry, or
mandatory messaging setup. In-process `BlockingQueue` is not a cross-process
queue; the existing connector interfaces do not provide a competing-consumer
queue. This example therefore uses a small application-local POSIX message
queue adapter that carries existing `Workers::Queue::Message` objects. Its
simple topic/newline/body framing is deliberately example-local. No production
messaging backend, public API, or library dependency is added.

The example chooses a fixed quota of two jobs per child so that every child
must participate without depending on OS scheduling fairness. It is not a
long-running broker consumer, does not demonstrate load balancing under unequal
workloads, and does not implement acknowledgements, retry, durable processing,
or exactly-once delivery after failure. The parent checks duplicates and
missing results in the successful demonstration only. Named queue operations
have bounded per-operation waits (five seconds using POSIX absolute realtime
clock deadlines); CTest adds a 30-second test timeout. The owner closes and
unlinks the private, uniquely named queues on normal completion and handled
failures; abrupt parent termination may leave named queues for external cleanup.

## Build and run

Requirements: Linux with POSIX message queue support (kernel CONFIG_POSIX_MQUEUE,
accessible queues in the current IPC namespace and sufficient per-user queue
limits), including capacity for two queues of eight 128-byte messages, and the
installed SyError 1.0 CMake package. No external message broker is needed.
The current process-body implementation must start from a single-threaded,
quiescent parent; no host thread is started before the process group. By default no Workers-managed isolation is requested. An optional externally
managed cgroup v2 resource domain may be supplied as described below.

```sh
cmake -S . -B build/message-queue-example \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PREFIX_PATH=/path/to/syerror/install \
  -DWORKERS_ENABLE_PROCESS_RUNTIME=ON \
  -DWORKERS_BUILD_EXAMPLES=ON \
  -DWORKERS_BUILD_EXECUTION_TESTS=ON
cmake --build build/message-queue-example --target workers_example_process_group_message_queue -j
ctest --test-dir build/message-queue-example \
  -R '^workers_example_process_group_message_queue$' --output-on-failure
```

The executable is also runnable directly:

```sh
./build/message-queue-example/out/examples/workers_example_process_group_message_queue
```

The last output line is `Processed 8 jobs across 4 distinct child processes.`
Job ordering and PID assignment can vary between runs. The example target is
not built in the Core-only configuration.

## Optional shared resource domain

The same executable accepts three optional arguments: the path to an existing
externally delegated cgroup v2 domain, its configured finite `memory.max` in
bytes, and its configured finite `cpu.max` quota in microseconds (period
100000). For example, with a suitable externally configured domain:

```sh
./build/message-queue-example/out/examples/workers_example_process_group_message_queue \
  "$DELEGATED_GROUP" 268435456 200000
```

Workers verifies the requested limits and membership before any consumer body
runs. It does not configure or remove the external cgroup. The manager and
body must preserve the boundary; this is not a security sandbox. The default
no-argument example remains unchanged. See [Workers API](api/workers.md).
