# Process runtime (Linux) — detailed contract and history

**Current reading:** see [process API](api/process.md) and [restart guide](api/restart.md) for current contracts.

This component is **opt-in**: `-DWORKERS_ENABLE_PROCESS_RUNTIME=ON`. The library
is `Workers::process` (installed target and build-tree alias). The historical
target `Workers::workers_process` remains supported in source builds and installed packages and refers to the
same archive. Neither is available when process runtime is disabled. The public
parent API is `include/Workers/process/process_worker.hpp`. See the
[compatibility and ownership contract](public/stability.md).

## Execution modes and scope

The default `ProcessSpec` starts an executable without an application IPC
channel or READY handshake. Explicit `legacy_request_reply = true` enables
bounded correlated request/reply IPC over fd 3. Other nonstandard descriptors
are closed via the required Linux spawn file actions. A nonempty environment
list replaces the inherited environment; working directory and standard
streams can be configured explicitly. The worker owns a direct child, not an
arbitrary descendant tree. Neither execution mode alone is a sandbox; use
[LinuxIsolation](api/runtime.md) for mandatory supported kernel restrictions.

## Runnable parent/child example

The example is separate from the test suite and demonstrates startup, READY,
correlated byte request/response and orderly shutdown:

```bash
cmake -S . -B build/process-example \
  -DWORKERS_ENABLE_PROCESS_RUNTIME=ON \
  -DWORKERS_BUILD_EXAMPLES=ON \
  -DWORKERS_BUILD_TESTS=OFF \
  -DWORKERS_BUILD_PROCESS_TESTS=OFF
cmake --build build/process-example --target workers_example_process_parent -j
./build/process-example/out/examples/workers_example_process_parent \
  "$PWD/build/process-example/out/examples/workers_example_process_echo_child"
```

The parent (`examples/process_parent.cpp`) uses only the public header and the
`Workers::process` CMake target. The companion child
(`examples/process_echo_child.cpp`) uses the repository-local legacy peer and private wire protocol. The child-side helper is not installed; see [historical request/reply](child_channel.md).

## Tests and release gates

The release-quality tests require Catch2 v3. Run `cmake --build --preset qualification --target coverage`
to build and run the full CTest suite and enforce **100% executable production
line coverage**. Separately run `cmake --build --preset qualification --target sanitize` for ASan/UBSan
and `cmake --build --preset qualification --target stress-soak` for repeatable queue/threadpool stress.
These targets use independent build directories; one passing gate does not
establish the results of the others.

See [acceptance](acceptance.md) for release criteria.

## Finite admission

In Workers 1.0.0, `request()` refuses saturation immediately
with `ErrorCode::resource_limit` and ID zero before copying the payload or
sending a frame. Retry only when capacity is available. The worker remains
running. Concurrent outstanding calls (including completed responses not yet
collected) reserve a slot each. The slot count is
`clamp(64 MiB / max_frame_size, 1, 64)` using integer division; start validates
that the frame limit is positive. For example, the default 1 MiB frame limit
permits 64 outstanding calls; 32 MiB permits two. A larger-than-64 MiB explicitly
configured frame keeps one slot for compatibility. Each slot conservatively
reserves one maximum-sized payload in each direction; the receiver can also
hold one frame under construction. This is a payload reservation bound, not an
RSS bound; metadata, allocation overhead, kernel buffers, caller-owned input
and returned responses are not included. Unsent saturation does not consume a
correlation ID. Existing timeout and shutdown semantics are unchanged.

## Request cancellation and lifecycle

Basic hard cancellation before admission returns ID zero and leaves the worker
running. An admitted winning hard cancellation retires the worker and can affect
other requests. Configured response-timeout `keep_worker` retains admission
until the late response is consumed or the session retires. Cooperative
cancellation is advisory and requires a negotiated legacy READY capability;
no form rolls back application side effects. See [process API](api/process.md).

Before spawn, incompatible SIGCHLD disposition (explicit SIG_IGN or
SA_NOCLDWAIT) is rejected. Keep compatible disposition and exclusive reaping
throughout the direct child's lifetime; other children may coexist, but do not
use wait operations that consume a Workers-owned status. Confirmed ECHILD
retires the channel, preserves already published results, reports ownership
failure and never invents exit status or signals that recorded PID again.

Startup and public shutdown serialize their complete lifecycle operations.
The legacy receiver and independent joined exit observer use the state lock
for observations and terminal publication; the observer polls at a nominal
50 ms interval, interruptible on stop. Already published terminal outcomes
are immutable. Shutdown must join the owned threads. Caller lifetime must
cover all concurrent calls and callbacks.

The graceful deadline, optional TERM grace and explicit reap budget are
separate. Reap timeout or failed termination leaves unresolved ownership for
retry; emergency automatic reap polling has a 1000 ms budget. Failed startup
and destruction retain synchronous cleanup until actual collection or confirmed
ownership loss, retrying unresolved cleanup with a nominal 10 ms pause. A
permanent OS or thread-progress failure can block cleanup indefinitely. No
whole-call hard deadline or detached cleanup thread is promised. A failed pool
replacement does not invalidate its previous generation or unrelated live slots.

## Synchronous callback reservations

Tree dispatch and direct/pool delivery revalidate policy, session and generation
before establishing logical reservations. Application callbacks run without the
physical lifecycle mutexes; RAII releases reservations on return or exception.
External invalidation and retirement drain the relevant reservations; unsupported
same-thread lifecycle mutation is refused. Queued delivery revalidates the
item when consumed. Read-only queries and enqueue may proceed without draining
an active callback. Calls must not wait on their own reservation or introduce
cross-owner cycles. Owners must remain alive through all callbacks and monitor
shutdown. See [ownership](public/stability.md).

## Policy-backed launch

See [policy-backed process worker](process_policy.md). The optional resource
wrapper requires explicit legacy IPC, and is separate from LinuxIsolation.

## Restart cause and automatic supervision

`ProcessWorker::restart_cause()` reports the established retirement reason;
`ProcessPool::restart_cause(handle)` reports that reason for a current slot
(`nullopt` for an invalidated handle). Both are synchronized observations,
not callbacks. `RestartCause::none` means no cause has been established.
A known cause can precede collection of a child. `exit()` and `unexpected_exit()`
continue to return the actual kernel wait status; a cause never fabricates
that status or authorizes replacement of a child still owned but not reaped.

| Cause | Automatic decision |
|---|---|
| `clean_exit` (exit status zero, no earlier retirement reason) | Leave the slot stopped. |
| `crash` (nonzero exit or unrequested terminating signal) | Eligible for bounded replacement, subject to explicit pool policies. |
| `protocol_violation` (confirmed runtime framing or correlation error) | Retire the channel and child as before; no automatic replacement. |
| `startup_failure` (failed start including failed READY) | No initial pool auto-start; a failed replacement consumes an automatic attempt and delays the next tick to at least 200 ms. |
| `parent_requested_termination` (parent retirement including hard timeout/cancel and ordinary shutdown) | No automatic replacement. |
| `transport_failure` (broken channel without established child exit or confirmed framing violation) | No automatic replacement. |
| `unknown` (ownership lost without a known cause) | No automatic replacement; no invented exit record. |

A confirmed protocol error is retained independently of the subsequent
collection signal. For ordinary retirement, observe existing exit evidence
before attributing a new cause; first established retirement reason wins.
If the independent exit observer publishes a terminal result before the
receiver recognizes any protocol violation, classify the observed exit; do
not infer unseen wire evidence. A failed replacement leaves the old slot
lifetime and its cause unchanged; the failed attempt's `Status` remains the
explicit tick result, not a fabricated exit of that old lifetime.

The automatic `ProcessPoolSupervisor` has eight replacement attempts per
explicit start session across all slots, one attempt per tick, with a minimum
100 ms interval and round-robin fairness. Failed replacement attempts are
also charged; the next tick after one waits at least 200 ms. Explicit rolling
successful-restart budgets, backoff and latched crash-storm policies remain
applicable. Only actual crash-classified lifetimes count toward the storm
guard, once per generation. Direct caller-driven `supervise_once()` retains
explicit replacement of a reaped slot regardless of cause, subject to the
configured policies; it is not an unlimited default automatic loop.
Applications scheduling their own manual ticks are responsible for bounds.


## Structured timeout options

`ProcessSpec::timeout.process` accepts durations or `Workers::timeout::off`:

```cpp
using namespace std::chrono_literals;
Workers::process::ProcessSpec spec;
spec.executable = "/path/to/child";
spec.legacy_request_reply = true; // explicit READY/request timing
spec.timeout.process = {
    .startup = 5s,
    .request = Workers::timeout::off,
    .shutdown = 2s,
    .termination = 100ms,
    .reap = 1s
};
```

Unset members inherit the existing defaults: startup 2000 ms, request
1000 ms, shutdown 1000 ms, optional TERM grace off, and reap 1000 ms.
Structured zero and `timeout::off` disable the corresponding time budget;
negative or non-finite values are invalid. Positive sub-millisecond budgets
are rounded up. Disabling startup, request, or graceful shutdown may result
in an unbounded wait for a noncooperating child. Disabling TERM grace skips
that optional phase, not mandatory hard cleanup. Disabling the explicit
shutdown reap budget waits for collection after a successful hard signal;
a failed signal never authorizes an indefinite wait. The independent bounded
emergency cleanup and receive-session limits remain in force. No process
ownership obligation is disabled. A failed shutdown command still retires
its owned child rather than waiting indefinitely for a command that was not
sent. Explicit `shutdown_with_deadlines()` retains its existing positive reap
argument contract; old scalar `*_timeout` fields retain their legacy positive
validation when no structured override is given. Prefer the structured form
for new code. The optional TERM and reap budgets retain their one-hour upper
bound. The shutdown, termination and reap budgets also apply to ordinary executable
workers. READY and request timeouts govern only the explicit legacy IPC mode;
they are not interruptible spawn or application-readiness deadlines.
