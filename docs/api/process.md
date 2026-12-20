# Process API — current 1.0.0 candidate

Namespace `Workers::process`, opt-in Linux package (`Workers::process`).
Use an absolute trusted executable path. Ordinary execution needs no child-side Workers protocol. The old [request/reply path](../child_channel.md) is explicit transitional compatibility. The parent owns a direct child; this is not a descendant
supervisor, peer authentication, or an OS sandbox.

| Type | Header / operation |
| --- | --- |
| `ProcessWorker` | `process_worker.hpp`: start, request, shutdown, escalation/deadlines, state, exit, restart_cause |
| `ConfiguredProcessWorker` | `configured_process_worker.hpp`: explicit IpcLimits, response-timeout policy, hard cancel |
| `CooperativeProcessWorker` | `cooperative_process_worker.hpp`: cooperative capability handshake and request with stop token |
| `PolicyProcessWorker` | `policy_process_worker.hpp`: resource/sandbox subset before target exec, configured IPC, hard cancel and timeout policy |
| `ProcessPool` | `process_pool.hpp`: fixed slots, start/shutdown, current generation handles, exit/cause, explicit supervision |

Wrapper types expose state/exit but do not expose `restart_cause()`; use the
basic worker or a current pool slot for that query. The policy wrapper does not
negotiate cooperative cancellation. There is no policy-backed pool API. The old policy and cooperative wrappers currently require explicit legacy request/reply; unsupported combinations reject before spawn. The independent LinuxIsolation capability remains unchanged.

## Configuration and status

`ProcessSpec` includes executable, arguments, startup (2000 ms), request (1000 ms),
shutdown (1000 ms) deadlines, maximum frame size (1 MiB), replacement environment
(nonempty list of KEY=VALUE entries, otherwise inherit), optional working directory,
and independent stdin/stdout/stderr inherit/null_device policies. By default no application IPC descriptor is inherited. Explicit `legacy_request_reply = true` selects the old fd 3 protocol; unrelated inherited descriptors are closed. Capture and arbitrary handle maps
are not shipped. On the standalone path the legacy handshake/request limits have no message operation to govern; the startup budget is not an interruptible `posix_spawn` deadline. The caller must keep trusted paths and configuration stable.
`Status` converts to true only for `ErrorCode::none`; inspect `code` and the
human-readable `diagnostic`. `Response` contains status, correlation ID and byte
payload. Do not treat an error payload as successful work or retry an admitted
request as though it never executed.

| Error category | Codes |
| --- | --- |
| Configuration / spawn | `invalid_configuration`, `unsupported_feature`, `spawn_failed`, `policy_verification_failed` |
| Startup / protocol | `startup_timeout`, `handshake_failed`, `protocol_error`, `transport_error` |
| Admission / request | `resource_limit`, `request_timeout`, `request_cancelled`, `worker_exited` |
| Shutdown / collection | `shutdown_timeout`, `termination_failed`, `reap_timeout` |

## Finite admission (legacy request/reply only)

For the legacy API, capacity is clamp(floor(64 MiB / max_frame_size), 1, 64).
Configured, cooperative and policy wrappers use the minimum of
`max_in_flight_requests` and the outbound/inbound payload budgets each divided
by `max_frame_size` (integer floor). `IpcLimits` defaults are 64 MiB per direction,
64 requests and a 4096-byte handshake. Invalid zero capacity and invalid frame/
handshake bounds fail startup. Every admitted request reserves a maximum-sized
payload each way until collected or safely retired. Admission saturation returns
`resource_limit` and ID zero before copying/sending; retry only when capacity is
available. Reservations exclude metadata, wire headers, allocator overhead,
kernel buffers, one receiver frame and caller-owned response storage: not RSS.

Concurrent calls share a correlated channel; responses may arrive out of order.
Unknown/duplicate response IDs and malformed frames are rejected according to
the protocol. A published terminal result is not overwritten by later events.

## Cancellation, timeouts and ownership

| Operation | Contract |
| --- | --- |
| Basic request | Default timeout retires the worker; other pending work may fail |
| `request_with_timeout_action(..., keep_worker)` | Response-wait timeout can retain worker; late response holds reservation until consumed or retirement. Transmission/framing errors still retire the channel. |
| `request_with_hard_cancel` | Pre-admission stop: ID zero, no worker retirement. Admitted winning cancellation retires worker; stop callback may block during cleanup. |
| Cooperative request with stop token | Request-local advisory cancellation; child must process cancel and settle with one terminal reply. No application side-effect rollback. |
| `start()` | Standalone: successful spawn and lifecycle observation; no application readiness handshake. Explicit legacy mode: READY and receiver setup required. Failed startup retains existing synchronous owned-child cleanup. |
| `shutdown()` | Standalone: SIGTERM; legacy: SHUTDOWN frame. Graceful deadline followed by forced fallback; actual exit record preserved. |
| `shutdown_with_escalation(grace)` | Optional TERM grace after graceful deadline, 0 to one hour. |
| `shutdown_with_deadlines(grace, reap)` | Explicit separate reap budget; on timeout retain ownership for retry. |

The automatic reap polling budget is 1000 ms; it is not a bound on complete
shutdown, startup cleanup, callback drain or destructor. Persistent OS failure
can prevent synchronous cleanup from returning. The independent observer has
a nominal 50 ms interval, not a real-time guarantee. A confirmed ECHILD marks
ownership failure, retires the channel and does not fabricate a wait status.
Maintain compatible SIGCHLD disposition (no explicit SIG_IGN or SA_NOCLDWAIT)
and exclusive reaping; never independently wait for or manipulate owned children.
Coordinate owner lifetime with all calls and callbacks; destruction cannot race
with use. See [detailed lifecycle contracts](../process_runtime.md).

## Callback and restart boundaries

Delivery callbacks are synchronous and protected by logical reservations, not
lifecycle mutexes during application code. External lifecycle invalidation drains
reservations; unsupported same-thread lifecycle mutation is refused. Avoid
waiting in a callback for operations requiring its own reservation to drain or
cyclic dependencies across owners. No arbitrary deadlock-freedom claim.
See [restart policy](restart.md), [policy-backed worker](../process_policy.md),
and [ownership and stability](../public/stability.md).
