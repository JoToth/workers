# ProcessPool restart and supervision

`Workers::process::ProcessPool` owns fixed slots. `slot_handle(index)` returns
an optional generation-aware token. Recheck `is_current(handle)` and reacquire a
handle after replacement; an index alone does not identify a lifetime. The
pool's `unexpected_exit(handle)` and `restart_cause(handle)` return optional
observations, not permission to signal or reap a child. `ProcessWorker::exit()`
is the actual collected exit record; the cause is separate and can precede reap.

| RestartCause | Automatic behavior |
| --- | --- |
| none | No established retirement reason |
| clean_exit | Leave stopped |
| crash | Eligible only after observed collection, subject to limits |
| protocol_violation | No automatic replacement |
| startup_failure | Failed initial pool start does not create an active pool; failed replacement retry consumes an attempt |
| parent_requested_termination | No automatic replacement |
| transport_failure | No automatic replacement |
| unknown | No automatic replacement; no invented exit |

The first established reason wins; unseen protocol evidence cannot be inferred.
A failed replacement does not invent an exit or invalidate the old generation.
A successful replacement invalidates only its own slot. A childless replacement
failure preserves other active slots. If explicit shutdown cannot resolve
ownership, keep the pool alive and retry cleanup.

## Explicit and automatic supervision

The overloads of the pool constructor accept **one** of `RestartBudget`,
`RestartBackoff`, `RestartStormGuard`, or no optional policy. Do not assume a
combined public configuration object. Budget counts successful replacements in a
rolling window; backoff is capped exponential delay; the storm guard counts only
crash lifetimes once per generation and stays latched. Manual `supervise_once()`
can explicitly replace a reaped terminal slot regardless of cause, subject to
its configured policy. Applications that schedule manual ticks must impose bounds.

`Workers::runtime::ProcessPoolSupervisor` requires a live logical `Supervisor`,
its worker handle, and an existing pool. The referenced owners must outlive the
adapter. The monitor has a common eight-attempt budget per explicit start
session, minimum 100 ms between automatic ticks, 200 ms after a failed startup,
and round-robin slot selection. Failed replacement attempts count. No automatic
budget refill; stop then explicit start opens another session. Stop joins the
monitor. This is not a globally enforced rate limit across caller-created
monitors. Stop the monitor before tearing down its referenced owners. No replay
of application work or exactly-once execution is implied.

See [process lifecycle](process.md) and the detailed [runtime contract](../process_runtime.md#restart-cause-and-automatic-supervision).
