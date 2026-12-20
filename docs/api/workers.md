# Direct Workers API

Include `Workers/Workers.hpp` and link `Workers::Workers`. The everyday API
uses the `Workers` namespace; no application-owned Runtime, Environment,
context ID or lease is required. The existing component headers and advanced
execution contracts remain available. This is a development snapshot, not a
completed 1.0.0 release.

## Submit work

```cpp
#include <Workers/Workers.hpp>
#include <chrono>
#include <iostream>

int main() {
    auto request = Workers::push([] { return 42; });
    if (!request) return 1; // admission failed
    if (!request.wait_until(std::chrono::steady_clock::now() + std::chrono::seconds(5))) return 2;
    if (auto result = request.take_result()) std::cout << *result << '\n';
    else return 3; // execution failed
    return Workers::stop() ? 0 : 4;
}
```

`Request<T>` is returned directly. Its boolean conversion and `status()`
report admission, not task success; `error()` provides a SyError diagnostic
on rejection. `take_result()` returns the task outcome (`Status` for void,
a checked value-or-error for other types). Check it before dereferencing.
Waiting does not cancel the task. The result can be consumed only once; the
request can survive a successful `Workers::stop()`. A moved-from ticket is
invalid. Access to an individual ticket must be serialized by its owner,
except that concurrent `cancel()` calls are permitted while the ticket is
not being moved, consumed or destroyed.

## Cancel local work

```cpp
#include <Workers/Workers.hpp>
#include <stop_token>

auto request = Workers::push([](std::stop_token stop) {
    while (!stop.stop_requested()) {
        // Perform one bounded unit of work.
    }
});
// Later, when cancellation is requested:
if (request) {
    auto status = request.cancel();
    // Check status: cancellation may have lost the race with completion.
}
```

A callable that accepts a `std::stop_token` (and cannot be called without
arguments) is eligible for cooperative cancellation. Existing nullary
callables retain their original semantics, including generic callables that
accept both forms. Cancellation of a queued task wins against dispatch
atomically: the task body is not executed. The queued wrapper is retired by
the backend normally; its reserved capacity is not released early. For a
running cooperative task, cancellation publishes the terminal `cancelled`
outcome and requests stop. It does not kill a thread or guarantee that the
callable has stopped. A running nullary task rejects cancellation with
`unsupported_feature`. A repeated cancellation or a cancellation after
completion returns `invalid_state`; a rejected or moved-from ticket returns
its existing admission error. Completion and cancellation cannot overwrite
one another. `ready()` is about the caller outcome, not physical settlement.
The permit remains held until the callable and wrapper are retired, even
if the result was consumed or the ticket was destroyed. Dropping a ticket
never requests cancellation.

Stop callbacks follow the C++20 stop-token contract and can run synchronously
on the cancelling thread; no Workers internal lock is held during the signal.
Callbacks must not throw or synchronously wait for work whose completion
depends on that callback (including a blocking join or stop of its own task).
The user callable must cooperate with the token to terminate promptly.
`wait_until()` remains observational; it does not set or change an execution
deadline.

## Set a local execution deadline

```cpp
using namespace std::chrono_literals;
auto request = Workers::push({
    .timeout = {.thread = {.task = 2s}},
    .timeout_action = Workers::TimeoutAction::request_stop
}, [](std::stop_token stop) {
    while (!stop.stop_requested()) {
        // Perform one bounded unit of work.
    }
});
```

The options-first overload also accepts `.deadline` as an absolute
`std::chrono::steady_clock::time_point`. Supply only one of `timeout.thread.task` and
`deadline`. An explicit absolute deadline takes precedence over an inherited relative default. A relative timeout is converted once at the public entry point,
so startup, worker selection, queueing and execution consume the same budget.
An expired absolute deadline is rejected before admission. A negative or overflowing
relative duration or conflicting configuration is invalid; zero and `Workers::timeout::off` disable the relative timeout, and a deadline that
expires during worker selection is rechecked before admission. Worker creation
already performed during lazy startup is not rolled back merely because a
submission subsequently expires.

### Structured timeouts and defaults

`Workers::timeout` is a lightweight value type in `<Workers/timeout.hpp>`.
A duration is supplied directly; an unset value inherits, `timeout::off` and
`0ms` both disable a time limit, and a negative, non-finite or overflowing
value is invalid. No string parsing or global `off` identifier is involved.

```cpp
using namespace std::chrono_literals;
Workers::start({.timeout = {.thread = {.task = 30s}}});
auto task = Workers::push({
    .timeout = {.thread = {.task = Workers::timeout::off}}
}, [] { /* no task time limit */ });
```

Namespace-level submissions use the service default; `worker.push()` also
honors an explicit worker/context default. A task-level override takes
precedence. Explicit `create_worker()` does not change the service default.
The default local task time limit is off. `wait_until()` still observes the
request and does not change the execution deadline. `request_stop` requires
an active deadline and a compatible callable.

The shared `TimeoutOptions` layout contains `process`, `thread` and
`transport` groups. At this checkpoint, direct Workers callable submissions
and host contexts enforce only `thread.task`. The ordinary process worker
accepts `process.shutdown`, `process.termination` and `process.reap`; request
and application-handshake/startup timing are not part of this path. Transport
limits remain on standalone `TlsChannelOptions`. Unsupported settings are
rejected, not silently ignored.
See [process policy](../process_policy.md) and [process runtime](../process_runtime.md).

`TimeoutAction::keep_running` is the default: the caller receives
`deadline_exceeded` when the deadline expires, but a running callable is not
stopped. An expired queued callable is skipped regardless of action.
`TimeoutAction::request_stop` additionally requests cooperative stop for a
running token-aware callable. It requires a deadline and a token-aware
callable; a nullary callable is rejected. Neither action kills a thread.
The outcome is published before the stop signal, and it does not release
admission capacity before physical retirement. Check the outcome returned by
`take_result()` (not admission `status()`) for `deadline_exceeded`.

Each execution service starts at most one owned deadline coordinator lazily.
Completed/rejected wrappers deregister their deadlines; stop joins the
coordinator without waiting for distant deadlines. Stop callbacks may run on
that coordinator or a worker and must be nonblocking and nonthrowing. A slow
callback can delay other timer notifications; this is not a hard-real-time
timer. Dispatch and completion also check the deadline, so delayed notification
does not intentionally permit expired queued work or late success. Competing
cancellation, completion and timeout transitions publish exactly one outcome.
Process termination on timeout is not part of this local callable API.

## Configure or select a worker

```cpp
if (auto worker = Workers::create_worker({.thread_type = Workers::ThreadType::dedicated})) {
    auto request = worker.push([] { return 7; });
    if (!request) { /* inspect request.error() */ }
    if (worker.stop()) (void)worker.remove();
}
```

Creation starts the requested worker. An unqualified first `push()` creates
one pooled local worker with one lane and a finite 64-task outstanding limit.
An options-first initial push may specify the initial lane count or thread
type. First explicit creation starts only the requested context. A subsequent
`Workers::push(options, callable)` selects an existing eligible worker; it
never silently changes the placement or creates a new context on saturation
or mismatch. `try_get_worker(options)` is existing-only and never creates a
worker, including before initial startup. It does not reserve capacity.

The supported selection constraints are `placement`, `lanes`, `thread_type`,
`isolation` and `affinity`. `WorkerOptions` also configures context resources,
including `max_outstanding`. Dedicated mode requires one lane. Options precede
the callable. `wait_until` is observational. Deadline options apply to
submission, not worker selection. Additional automatic worker creation is
not implemented.

### Scheduling and CPU affinity

```cpp
auto worker = Workers::create_worker({.lanes = 4});
if (worker) {
    auto request = worker.push({
        .priority = Workers::Priority::high,
        .routing_key = 42
    }, [] { return 7; });
    // Check admission and outcome as usual.
}
```

`Priority::low`, `normal` (default), and `high` order queued tasks within a
lane; equal priority retains FIFO insertion order. Running tasks are not
preempted. This is not OS thread priority or a global ordering across lanes;
continuous higher-priority arrivals may delay lower-priority tasks.
`routing_key` is a 64-bit integer mapped to a lane by key modulo lane count.
It is strict by default, so it cannot be stolen; `.strict_routing = false`
allows best-effort stealing when another lane finishes its own work. Keys
are local to a context, not global worker identities. For stable placement,
use the same worker/context and lane count. Priority may reorder different
priority requests with the same key; this is not a separate serial-key
scheduling contract. Untargeted built-in work keeps round-robin lane dispatch.
Namespace-level submission skips contexts whose capacity is already full;
this is advisory selection, followed by actual admission. It may still
return `resource_exhausted` if capacity changes concurrently.

```cpp
// Linux example; choose actual permitted CPU IDs for the application.
auto pinned = Workers::create_worker({.lanes = 2, .affinity = {2, 3}});
if (pinned) {
    auto request = pinned.push({.routing_key = 1}, [] { /* work */ });
}
```

An explicit nonempty affinity list must contain distinct CPU IDs and at
most one entry per lane. Lane i is pinned to entry i modulo the list length.
The built-in Linux pool verifies the singleton kernel CPU mask during startup;
a failure rolls back startup. Legacy `pin_threads` remains best effort. A nonempty
selection or submission affinity list is an exact ordered mapping requirement,
not a command to repin an existing worker. An initial lazy namespace push may
create a pool with one lane per CPU ID if `lanes` is not specified. Empty means
no explicit pinning at creation and no restriction at selection. CPU affinity
is not security isolation; the startup verification assumes application tasks
and external code do not subsequently alter the worker's CPU mask. Trusted
custom backends must verify their claimed mapping and opt in to scheduling
before receiving nondefault priority or routing requirements. Unsupported
requirements are rejected, not silently ignored.

A worker handle is non-owning and copyable; dropping it does not stop or
remove the worker. `if (worker)` checks validity, not readiness or capacity.
`worker.start()`, `worker.stop()` and `worker.remove()` are explicit operations.
A stopped handle remains valid until removal or service shutdown; submission
to a stopped worker is rejected. Old handles cannot bind to a new service
generation. Callers must check returned status; a race can invalidate a handle
after a successful lookup.

## Lifecycle and customization

The direct namespace functions share one process-wide, library-owned
execution service. There is no mandatory application-visible environment.
Use `Workers::start(worker_options, components)` before first use to configure
it, including user-owned or borrowed factories, scheduler, supervisor policy,
isolation provider, transport factory and error handlers. The `Components`
alias and `own()` / `borrow()` are available in the same namespace. Borrowed
components must outlive successful `Workers::stop()`; an owned component is
not a hidden default replacement. Use independent standalone components for
independent execution environments.

`Workers::stop()` closes admission and drains built-in accepted work. On
successful stop only explicit `Workers::start()` opens a new generation;
there is no lazy restart. A failed startup or cleanup retains the service
and rejects new work until explicit stop succeeds. An overlapping lifecycle
operation can return busy; retry stop from an external owner. Calling stop
synchronously from a task of the same service returns would_deadlock. The
service lock is not held across component callbacks or joins. Explicit stop
before application/static teardown is required when borrowing components and
recommended for every application. Normal static destruction drains the
built-in service; concurrent external API use during process teardown and
nonterminating or nonconforming custom backends are not supported.

Use `Workers::report_error(status)` to explicitly dispatch to the configured
SyError handlers while the service is active. Rejected calls carry their own
status regardless of observers. No automatic logging is imposed.

## Standalone and isolated execution

`Workers::ThreadPool` and `Workers::Supervisor` alias the existing standalone
components. In a process-enabled package, `Workers::ProcessWorker`,
`Workers::ProcessPool` and `Workers::Isolation` are also available; link the
appropriate `Workers::process` target for the process components. The
underlying process and isolation APIs retain their own policy/status types.
See [process API](process.md) and [process policy](../process_policy.md).

An arbitrary captured C++ callable cannot be transferred through IPC. A push
requiring non-host placement or isolation is rejected rather than executed
without the requested protection. The direct options describe a worker, not
an executable image. Explicit executable launch remains available through the
existing low-level `ProcessSpec`/`ProcessWorker` and `execution::ContextSpec`
interfaces. Its exit/reaping and legacy compatibility contracts are unchanged.

## Autonomous worker body

```cpp
#include <Workers/Workers.hpp>

int main() {
    auto worker = Workers::create_worker(
        {.thread_type = Workers::ThreadType::dedicated},
        [] { /* application code */ });
    if (!worker) return 1;
    if (!worker.stop()) return 2;
    auto outcome = worker.body_result();
    if (!outcome || !*outcome || !**outcome) return 3;
    if (!worker.remove()) return 4;
    return Workers::stop() ? 0 : 5;
}
```

A body is a void-returning callable with application-defined arguments.
For example:

```cpp
auto worker = Workers::create_worker({},
    [](int count, const std::string& label) { /* application code */ },
    42, std::string("worker"));
```

The callable and decayed arguments are owned by the worker; invocation passes
stored arguments as lvalues so restart does not implicitly consume them.
Use `std::ref`/`std::cref` for explicit references and keep their referents
alive. A move-only stored argument can be received by reference, and a
move-only callable is supported. A by-value parameter must be constructible
from the stored lvalue. A plain invocation is preferred. If that signature
is not invocable, the host may inject `std::stop_token` as the first argument,
followed by application arguments. There is no application parameter schema.

The body runs once per successful start incarnation, independent of task
admission. It is never a `push` target. Existing-only `try_get_worker` may
find an active body worker; it is not an assertion that the worker consumes
tasks. Returning from the body makes the worker unavailable for selection,
not its handle invalid. Stop retires the execution context and removal
releases the stored callable. Explicit stop followed by start invokes the
same stored callable again. On the host, stateful captures and stored
arguments retain changes across starts. In a process, they are a private
fork snapshot and child-side mutations do not flow back to the parent.

`body_result()` is a checked result containing an optional Status: empty
until a completion is observed, success on normal return, `task_failed` on
uncaught exception/unsuccessful process exit, and `cancelled` when the
owned process is observed as terminated by the parent. It is retained after
worker stop until restart or removal. It is not available on task consumers.
Completion does not substitute for stop/physical retirement. A body can
begin before create_worker returns; service transitions may return busy.
Host `stop()` requests the optional cooperative token and drains; an
uncooperative host body must return. Task deadlines do not govern autonomous
bodies.

### Linux process-body path (constrained)

```cpp
// Before starting other parent threads; enable the Linux process runtime.
auto worker = Workers::create_worker({.placement = Workers::Placement::child},
    [](int n) { /* execute in the child process */ }, 42);
```

The built-in single-process body backend uses `fork()` and the existing
ProcessWorker ownership, exit observation, OS-signal stop/escalation and reap
contract. No executable image, application IPC handshake, task registry,
serialization or obligatory messaging is involved. A successful creation
means the child was launched, not that application initialization succeeded.
`process_exit()` reports the actual observed kernel exit status. Normal body
return exits with status 0; an uncaught exception exits with status 1.

**Precondition at every creation or restart:** the caller guarantees a
quiescent, single-threaded parent, including application/libraries and
compatible fork handlers; no concurrent thread creation or conflicting
signal handlers. The Linux `/proc/self/task` check refuses a non-singleton
or unobservable task set. This observation is not a synchronization proof;
the caller remains responsible for the precondition. POSIX does not support
arbitrary C++ execution in a child forked from a multithreaded parent without
exec. A body starts with a private copy of application state, not shared C++
references to the parent. Unrelated descriptors (FD >= 3) are closed in the
child, preserving the existing process-runtime default. Reopen resources
in the child rather than relying on inherited open descriptors. The body
must not use inherited parent Workers handles/Runtime objects or invoke
parent-wide exit handlers; return normally instead of calling `std::exit`.
The facade establishes a fresh child-local service for the body's own
Workers calls and drains it on normal return or exception. The process
runtime owns the direct child; this does not guarantee retirement of
arbitrary descendants on forced termination. SIGCHLD must remain compatible
with owned-child collection. No automatic cross-address-space `stop_token`
is injected: token-dependent process bodies are rejected, and process stop
uses existing OS-signal lifecycle mechanisms. This is not a sandbox.

The same precondition applies to a body group:

```cpp
auto group = Workers::create_worker(
    {.placement = Workers::Placement::process_group, .processes = 3},
    [](int n) { /* each process runs this body once */ }, 42);
```

This is a Workers-managed group of independent processes (not a POSIX
process group and not a remote task consumer). Each member receives its own
fork snapshot. The existing ProcessPool owns all children and rolls back a
partial startup. A group is available while at least one member is running;
`body_result()` is empty until every member's exit is observed, then reports
success if all succeeded, `task_failed` if any failed unexpectedly, or
`cancelled` if no member failed and at least one was terminated by the parent.
The aggregate result is retained after successful stop. A group's singular
`process_exit()` is unsupported; it cannot represent multiple exit records.
No automatic restart, process index injection or per-member task admission
is implied. Stop/reap budgets apply per child, not as one group-wide deadline.

Current support is the built-in host factory or constrained built-in Linux
child/process-group placement with one lane per process, no transport and no
explicit task timeout. The externally managed cgroup option below is the only
currently supported required-isolation body configuration. Cross-process
cooperative token and multithreaded-parent construction remain unsupported,
with no silent fallback to a local thread. Full shared cgroup and verified
optional isolation support is still required for 1.0.0.

`WorkerOptions` is now the facade aggregate, distinct from advanced
`execution::ContextSpec` (used by ExecutionFactory implementations). Rebuild
consumers of this internal candidate; the alias removal changes signatures.

### Optional shared cgroup v2 resource domain

Linux process bodies and process-body groups can explicitly request attachment
to an **existing, externally managed** cgroup v2 domain using a copyable
`CgroupHandle`. Opening it does not start the execution service:

```cpp
auto resources = Workers::open_cgroup({
    .path = delegated_group_path,
    .maximum_memory_bytes = 256 * 1024 * 1024,
    .cpu_quota_us = 200000
});
if (!resources) { /* inspect resources.status() and handle the error */ }
Workers::WorkerOptions options{
    .placement = Workers::Placement::process_group,
    .processes = 4,
    .cgroup = resources
};
auto group = Workers::create_worker(options, consumer_body, queue_config);
```

A specified handle implies required cgroup verification (explicit
`isolation=required` is also accepted; `provider_managed` is incompatible).
A default-constructed handle means no requested cgroup. Failed acquisition,
removed handles and inherited handles in a different process are not empty:
they fail admission without fallback. `status()` describes the local handle,
not continuous kernel attestation. The pinned directory identity and limits
are checked again at every startup. The handle is process-local, not a
serializable kernel identifier.

The path must be a non-root, writable/delegated cgroup v2 domain. The external
manager must already have configured the requested finite limits: `memory.max`,
`pids.max` (Linux counts tasks, including threads), and/or `cpu.max` (quota and
period in microseconds, period defaults to 100000). At least one limit must be
specified. Readback must match exactly, including kernel page rounding of memory
limits. A lower ancestor limit may additionally constrain the group. CPU quota
is a bandwidth limit (kernel burst settings can affect short intervals); memory
limits apply to memory charged to the cgroup, not all inherited fork pages or
shared memory charged elsewhere. The pids controller counts tasks; migration
can exceed its limit, so Workers also checks `pids.current` before release. Workers
never changes controller settings, creates/deletes the external directory, or
moves the parent or unrelated processes. The manager and the application body
must be trusted to preserve membership and limits; this is **not a security
sandbox** or continuous attestation. The parent verifies the real cgroupfs
identity and requested controller values, attaches only its owned children,
verifies their actual kernel membership, and releases their bodies only after
all members of the creation request pass verification. On failure, the internal
startup gate closes without authorization and existing ownership/reaping handles
cleanup. The gate is not an application messaging channel.

Multiple independently created workers may share copies of the same handle.
The runtime reserves the handle until worker removal (including stopped,
restartable workers), or successful runtime close. Copies alone are not
reservations. `resources.remove()` returns `busy` while reserved; on success
it invalidates every copy of that acquisition and releases the pinned directory
without deleting the external cgroup. Independently opening the same external
path creates another acquisition; retirement of one is not retirement of the
kernel group or other acquisitions. Dropping the last reference releases the
pin, never deletes the external group. Core-only builds reject `open_cgroup`.

Threads subsequently created within those child processes inherit their domain.
Stopping one worker does not delete the external group or stop its other members.
The pre-thread fork contract remains unchanged. Namespace/security isolation for bodies, continuous
verification and general dynamic process-body launch are not implemented by this checkpoint. Unsupported combinations fail
closed. Without the cgroup option, ordinary execution remains unchanged.

### Workers-owned cgroup hierarchy

`create_cgroup(CgroupCreateOptions)` creates an independent owned cgroup v2
resource domain. It returns the same process-local `CgroupHandle` as
`open_cgroup(CgroupOptions)`. Exactly one parent selector is required:
`delegated_path` (an explicit non-root native cgroup v2 directory) or `parent`
(a Workers-owned branch handle). The caller must arrange delegation and enable
all needed controllers in the external parent's `cgroup.subtree_control`
before calling Workers. Workers does not migrate the caller, enable controllers
in the external parent, elevate privileges, or adopt an existing native name.

```cpp
auto application = Workers::create_cgroup({
    .delegated_path = delegated_path,
    .name = "application",
    .maximum_memory_bytes = 1024 * 1024 * 1024,
    .cpu_quota_us = 400000,
    .allow_children = true
});
if (!application) { /* inspect status; handle cleanup_pending separately */ }
auto processing = Workers::create_cgroup({
    .parent = application,
    .name = "processing",
    .cpu_quota_us = 300000
});
auto messaging = Workers::create_cgroup({
    .parent = application,
    .name = "messaging",
    .cpu_quota_us = 100000
});
// Check both handles before starting work.
auto group = Workers::create_worker({
    .placement = Workers::Placement::process_group,
    .processes = 4,
    .cgroup = processing
}, consumer_body, queue_config);
```

Names are single ASCII alphanumeric/underscore/hyphen components (1–128
characters). At least one finite limit is required; managed memory limits must
be page aligned. `allow_children=true` enables exactly the configured controllers
in the new owned group. A branch is not a worker target (cgroup v2 no-internal-
process constraint); create leaf groups instead. Children can request only
controllers enabled by their owned parent. Ancestor limits apply in addition
to leaf limits. Owned ancestor identities and requested limits are verified at
startup, and their configured pids limits are checked after child migration
before body release. CPU quota is a cap, not a reservation or guarantee of cores.

Owned groups are explicitly retired, not deleted on handle destruction or
worker removal. A child reserves its parent until successful native removal.
`remove()` fails busy if a worker reservation, owned child, or native member/
child prevents deletion. No recursive deletion, migration or killing is used.
All copies become stale only after successful removal. Within the creating
process, repeating the same parent/name/configuration reacquires the existing
owned handle (including a cleanup-pending handle); different options fail busy.
Unknown existing native names are never adopted. Opening a locally owned group
as an external group is rejected. This is not a cross-process ownership registry.
The delegated subtree must be exclusively managed for Workers-owned names;
external rename/replacement and concurrent external mutations are unsupported.

Creation verifies the pinned native parent and new directory, writes limits,
checks controller readback, and rolls back on failure. If native rollback fails,
`status()` returns `cleanup_pending`; the returned handle cannot start work but
`remove()` can retry cleanup. If identity cannot be pinned or verified, removal
fails closed and requires operator reconciliation. Ownership is retained in the
creating process, not persisted across process exit. Core-only builds reject
`create_cgroup`. The `messaging` leaf above is a domain and can currently be used by a process body only. Managed threaded topology creation is not implemented.

Kernel qualification requires an explicitly delegated writable non-root parent
with memory, cpu and pids already enabled and sufficient ancestor limits. Set
`WORKERS_TEST_MANAGED_CGROUP_PARENT` to that directory, then run CTest matching
`workers_cgroup_managed_.*kernel`. A skipped test is not kernel qualification.


### Shared threaded cgroups for heterogeneous host workers

Use the same `CgroupHandle` for independent host bodies and task pools. The
external manager must provision a **threaded** cgroup v2 leaf in the calling
process's existing threaded resource domain and enable the required controllers.
Workers does not convert domains, move the caller or configure the external
hierarchy. A threaded handle accepts finite `cpu.max` and/or `pids.max` (task
count), not `memory.max`. A domain handle is not a host-thread target; a
threaded handle is not a process-body target. A shared domain-level memory
budget may cover a valid threaded subtree, but individual threads cannot have
independent memory accounting. Different native modes need different handles.

```cpp
auto resources = Workers::open_cgroup({
    .path = delegated_threaded_path,
    .cpu_quota_us = 200000,
    .mode = Workers::CgroupMode::threaded
});
auto dispatcher = Workers::create_worker({.cgroup = resources}, dispatcher_body);
auto processing = Workers::create_worker({.lanes = 4, .cgroup = resources});
auto sender = Workers::create_worker({.cgroup = resources}, sender_body);
// Check every handle before use.
auto request = processing.push([] { return 42; });
```

The built-in ThreadPool starts unpublished. Strict internal startup tasks run
on each lane and write only their own TID to `cgroup.threads`; the caller checks
all memberships, native identity and requested limits before making the pool
available or scheduling a body. A failed lane or final verification destroys
and joins the unpublished pool. The handle reservation persists through stop
and restart, until removal or successful service close. Application work is
not admitted on failure. This is startup evidence, not continuous attestation.
The external manager must keep the topology and configuration stable. Custom
execution factories cannot claim this verification. Use explicit worker handles
for task admission; generic push/selection does not select these host pools.
`Workers::start` with a cgroup is not supported in this checkpoint. No native
messaging connector/dispatcher options have been changed: a dispatcher body
can use the same host-worker API; built-in transport integration remains open.

For kernel verification set `WORKERS_TEST_THREADED_CGROUP` to the preconfigured
writable leaf and `WORKERS_TEST_THREADED_CPU_QUOTA_US` to its exact quota
(default period 100000). Run from a different leaf of the same threaded domain,
with sufficient ancestor limits and exclusive test use. Run
`ctest -R workers_cgroup_threaded_kernel --output-on-failure`. A skip is not
kernel qualification. No implicit migration or privilege changes are performed.

### Managed threaded groups

`CgroupCreateOptions::mode = CgroupMode::threaded` creates CPU-only groups under an already threaded, explicitly delegated parent (or an owned threaded branch). The parent must already enable CPU delegation. Ordinary domain parents are not converted. Memory and task limits are not accepted for managed threaded groups. Use the same `CgroupHandle` in worker options. The calling process must already belong to the appropriate threaded resource domain. Built-in messaging components are not yet integrated.

### Native application threads and supervised host pools

Use `Workers::create_thread` for a free application body. Unlike a task
worker, it has no task queue and its handle has no `push` method. The body
runs on a native thread and may accept a `std::stop_token` as its first
argument. The existing body-taking `create_worker` overload is retained for
compatibility, including its process placement forms.

```cpp
auto pool = Workers::create_pool({.lanes = 3});
auto dispatcher = pool.create_thread({}, [](std::stop_token stop) {
    while (!stop.stop_requested()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
});
auto listener = Workers::create_thread({}, [](std::stop_token stop) {
    while (!stop.stop_requested()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
});
// Check all acquisition results in production code.
auto attached = pool.add(listener, {.stop_with_pool = true});
auto counts = pool.thread_counts(); // owned: 4, handled: 1
// pool.push(...) uses the three task lanes, never the two free threads.
auto stopped = pool.stop(); // joins dispatcher; requests listener stop
auto removed = pool.remove(); // removes dispatcher; detaches listener
auto listener_stopped = listener.stop();
auto listener_removed = listener.remove();
```

Handled threads remain externally owned; the default `stop_with_pool` is
false. A handled thread can be detached without stopping it. A pool restart
restores task capacity; restart owned application threads explicitly. The
pool's cgroup, if specified, is inherited by owned threads; omit the child's
cgroup in this case. Affinity is configured independently of lane affinity.
Membership counts describe configured records, not currently running threads.
See [public ownership contracts](../public/stability.md) for lifecycle prerequisites.

### CPU affinity and cgroup cpuset

Linux CPU numbers are logical CPU IDs. `cpu_quota_us` limits CPU time;
`cpus` limits the eligible CPU set of a cgroup. Neither reserves exclusive
cores. A thread or initial child thread can further narrow the kernel's
allowed mask using `affinity`.

```cpp
// The caller must supply a writable, non-root delegated parent with cpuset
// already enabled. For host threads use an appropriate threaded domain.
auto group = Workers::create_cgroup({
    .delegated_path = delegated_threaded_parent,
    .name = "processing",
    .mode = Workers::CgroupMode::threaded,
    .cpus = {2, 3, 4, 5, 6, 7}
});
auto pool = Workers::create_pool({.lanes = 3, .affinity = {2, 4, 6}, .cgroup = group});
auto dispatcher = pool.create_thread({.affinity = {3, 5}}, dispatcher_body);
```

Always check acquisition results. A single-lane worker and a free thread
accept a CPU mask; a multi-lane worker/pool retains the ordered round-robin
lane-to-CPU assignment. `create_pool` still rejects more CPU entries than
lanes. A lane assigned one unavailable CPU cannot silently move to another.
The low-level `Worker::ThreadPool` retains its existing strict pinning API.

`strict_affinity` defaults to false. An explicit nonempty mask may be
narrowed by the kernel, but an empty intersection, duplicate CPU IDs, or
an ID outside the supported native mask is rejected. Strict mode rejects
any reduction. An empty request leaves the inherited mask alone. Host
lanes migrate into a configured cgroup before applying and reading back
native affinity; no user task is admitted before all lanes initialize.
Owned application threads inherit the pool cgroup; attaching a handled
thread does not change its resource placement.

Child bodies and process-group bodies with explicit affinity or cgroup
migration apply and read back affinity in the parent, while children wait
at the existing internal startup barrier. Without either option, fork
inherits the observed caller mask and no barrier is added. No application
IPC is required. The initial thread's mask
is inherited by newly created threads, but those threads may later change
it within the cgroup's effective cpuset. The single-threaded-parent fork
contract is unchanged. The explicit executable path also supports affinity
through its internal pre-exec gate; the historical request/reply
protocol path is not a substitute for that gate.

`requested_affinity()`, `effective_affinity()` and `affinity_report()` return
checked `Result` values. `effective` is the sorted union of the member masks;
`members` retains lane/child order. Reports describe the most recent
successful startup (or cgroup acquisition), not continuous kernel monitoring.
The last successful startup observation survives stop; restart replaces it.
Existing affinity selection filters still match the requested layout and
reject a known reduction, rather than silently selecting a partial match.

A successful reduction has an `AffinityWarning` in the report. When a
SyError delegate list is configured through `Components::error_handlers`,
the runtime also dispatches an `AffinityDiagnostic` to that list. A standalone
cgroup acquisition can supply its own `error_handlers` list in the options.
A typed delegate is `syerror::TypedErrorHandlerDelegate<Workers::AffinityDiagnostic>`;
its callback receives `diagnostic.details` (requested/effective/excluded CPUs,
context/member index or cgroup path). Handler failures do not change the
successful status. No direct stderr output is performed by the library.

For managed cgroups the requested set is intersected with the verified
parent's effective cpuset before writing `cpuset.cpus`. A branch enables
`cpuset` for children only when explicitly configured. External acquisition
never writes controller files: its nonempty `cpus` is an expectation for the
configured `cpuset.cpus` and the effective set must be a nonempty subset.
Strict mode requires equality. Managed/external groups require stable
external controller configuration during their use; the report is not a
continuous monitor. CPU hotplug, external reconfiguration, exclusive
cpuset partitions, and automatic threaded-domain conversion are outside
this contract. The native implementation currently supports CPU IDs below
`CPU_SETSIZE`.

## Executable affinity and managed in-process messaging

The existing explicit executable interface (`execution::ContextSpec`) now
accepts `affinity`, `strict_affinity`, and a domain `cgroup` handle for the
built-in single-child backend. The ordinary `ProcessSpec` API and the facade's
callable-body API remain unchanged. When a mask or cgroup is specified, the
parent gates the new PID, migrates it if requested, applies and reads back
its mask, and only then permits `execve`. The close-on-exec status pipe is
internal startup plumbing, not an application protocol. The exec-only path
can be used with an already-running host pool; the arbitrary C++ body fork
precondition is unchanged. The child uses `_Fork` and `close_range` on Linux;
unsupported syscalls fail closed. Affinity is a startup snapshot of the initial
thread, not a permanent constraint on future threads. The caller must not
mutate the inherited environment concurrently with launch or reap owned PIDs.
The external executable group backend remains unsupported.

For in-process messaging, the existing two-argument factory is unchanged.
The opt-in overloads reuse `ThreadOptions` and optionally an existing pool:

```cpp
#include <Workers/Workers.hpp>
#include <Workers/multinode/connectors.hpp>

// A valid threaded cgroup handle can be assigned to this pool.
auto pool = Workers::create_pool({.lanes = 2, .cgroup = group});
auto link = Workers::Multinode::make_inproc_link();
auto rx = Workers::Multinode::make_inproc(link,
    {.id = "receiver", .endpoint = 1},
    Workers::ThreadOptions{.affinity = {3, 5}}, pool);
rx->start(handler);
// ... publish through the peer connector ...
pool.stop();
rx->stop();
pool.remove();
```

The receive loop is an owned application thread, not a task lane. Without the
pool argument it is a standalone managed thread and can have its own cgroup.
For a pool with a cgroup, leave the receive thread's cgroup unset to inherit
it. Startup failure throws `std::runtime_error` rather than falling back to an
unmanaged thread. Stop joins/removes the managed receiver; the pool can also
stop it via its token. Connector lifecycle calls must be serialized by the
caller and not invoked from the receive callback. The link remains one-shot
once closed, as before.

### Managed TCP I/O thread

The original `make_tcp(TcpOptions)` factory and wire format remain available.
The optional overloads use the same `ThreadOptions` and pool ownership as inproc:

```cpp
auto tcp = Workers::Multinode::make_tcp(
    {.id = "tcp-rx", .listen_port = 45000},
    Workers::ThreadOptions{.affinity = {3, 5}}, pool);
tcp->start(handler);
// ...
pool.stop();
tcp->stop();
pool.remove();
```

Without the pool argument the I/O thread is a standalone managed thread.
An owned connector inherits the pool cgroup, uses no task lane, and stops on
its stop token. An invalid thread configuration throws on start; no fallback
thread is created. `start()` remains asynchronous with respect to network
readiness. The TCP transport remains single-peer, IPv4, and non-reconnecting;
`publish()` before connection is still best-effort (no queue or delivery ack).
Stop cancels nonblocking accept, connect, receive and send waits (25 ms poll
interval, not a hard shutdown deadline). Concurrent publishes serialize whole
frames. Publish runs in the caller's thread, not the managed I/O thread; its
CPU/cgroup therefore remains the caller's. DNS `getaddrinfo` and application
callbacks can still block shutdown. Lifecycle calls must be serialized with
pool lifecycle and must not be called from callbacks; the connector must
outlive concurrent publish calls. A stopped connector can be explicitly
started again; pool restart alone does not restart its I/O thread.

To qualify actual domain and threaded cpuset behavior, configure a Process
build with execution tests enabled, supply the two pre-delegated parent paths,
and run `cmake --build --preset qualification --target cpuset-check` (configure `WORKERS_QUALIFICATION_TEST_BUILD_DIR` to select the built test tree). A skipped test is not a pass.


### Managed MQTT network thread

Workers includes an optional MQTT 3.1.1 backend using libmosquitto >= 2.0. The
original `MqttOptions` layout and `make_mqtt(options)` symbol are unchanged.
The backend is OFF by default; enabling it without the dependency fails
configuration. The default factory also uses a standalone managed thread.

```cpp
auto mqtt = Workers::Multinode::make_mqtt(
    {.id = "telemetry", .broker_uri = "mqtts://broker.example:8883",
     .client_id = "node-01", .subscribe_topics = {"tasks/#"}, .qos = 1},
    Workers::Multinode::MqttSecurityOptions{
        .username = username, .password = password, .ca_file = ca_file},
    Workers::ThreadOptions{.affinity = {3, 5}}, pool);
if (!mqtt) throw std::runtime_error("invalid or unavailable MQTT connector");
mqtt->start(handler);
mqtt->publish({.topic = "results/node-01", .body = {0, 1, 255}});
// ...
mqtt->stop();
```

Without the pool, `ThreadOptions` can specify `.cgroup = messaging_group`.
With a pool, the thread is owned, inherits the pool cgroup, and consumes no
task lane. Thread configuration is enforced before network operations.
`mosquitto_loop_start` is not used. All connect/reconnect, publish, subscribe
and receive operations run on the managed thread. Lifecycle calls must be
serialized with pool lifecycle and must not be called from callbacks; the
connector must outlive concurrent publish calls. Pool restart does not restart
an old connector session. Explicit `start()` creates a new client session.

URI schemes: `mqtt://` / `tcp://` (default port 1883), `mqtts://` / `ssl://`
(default port 8883); bracketed IPv6 is accepted. No URI credentials, paths,
queries or fragments. TLS requires explicit CA file or directory; optional
client certificate and unencrypted private key must be supplied together.
Certificate and hostname verification are mandatory; no plaintext fallback.
Username/password over a plaintext URI are not encrypted. Keep credentials
out of logs. The original options and registry factory do not carry secrets;
use the typed `MqttSecurityOptions` overload for authenticated/TLS sessions.

`start()` checks client configuration and thread startup, not broker readiness.
`publish()` validates the topic and enqueues a binary payload; it is not a
broker acknowledgment. The bounded pending queue permits up to 256 messages
and 16 MiB of topic/payload bytes, plus one outstanding libmosquitto publish.
Full queue, invalid topic, or inactive session throws. Transient connection
failures retry with 250 ms–4 s backoff; subscriptions are reissued on connect.
QoS 0 may lose messages, QoS 1 may duplicate, and QoS 2 does not guarantee
exactly-once application effects. Stop is not a flush; unsent messages may be
discarded. The callback runs on the managed thread; exceptions terminate the
session without crossing the C callback boundary. A terminal asynchronous
failure stops the session; subsequent publish throws. The existing Connector
interface has no connection-ready or delivery-ack query. `mosquitto_connect`
and `mosquitto_reconnect` may block in DNS/TCP/TLS setup; callbacks may block
as well. The 25 ms loop interval is not a hard stop deadline.

MQTT is a broker transport, not an authenticated Workers execution-admission
channel. TLS authenticates the broker, not an individual publishing peer.
No raw MQTT bypass of execution authorization is provided. The U18 Linux runtime suite passed real libmosquitto broker/TLS/reconnect and delegated cgroup tests. For a targeted regression run, use `cmake --build --preset qualification --target mqtt-check` (configure `WORKERS_QUALIFICATION_TEST_BUILD_DIR` to select the built test tree) with
`WORKERS_TEST_MQTT_THREADED_PARENT` set to a suitable pre-delegated parent.
A skip is not qualification.

### Explicit IPC for isolated executables

The Process profile exposes `Workers::Isolation`, `Workers::IsolationPolicy`,
`Workers::IsolationRestriction`, `Workers::IsolationLaunchStatus`,
`Workers::FdMapping` and `Workers::LaunchOptions`. For controlled inherited
IPC endpoints, see [the isolation launch contract](runtime.md). This is
independent of ordinary process bodies, ProcessWorker request/reply and
Multinode connectors.
