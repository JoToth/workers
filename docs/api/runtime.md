# Runtime integration API

Namespace `Workers::runtime`. This is a set of trusted-host composition
interfaces, not a standalone scheduler, service, or authorization grant.
Use the [public header inventory](namespace_workers.md) for exact declarations
and [configuration](../configuration.md) for feature selection.

## Logical runtime and message delivery (core)

| Header | Public role |
| --- | --- |
| `domain_tree.hpp` | `DomainTree`: generation-aware domain and worker identities, parent/child hierarchy, resource accounting, capability revocation and subtree teardown. |
| `domain_capabilities.hpp` | `Capability`, `CapabilitySet`: logical host-issued rights, not kernel credentials. |
| `domain_resources.hpp` | `ResourceLimits`, `ResourceAmounts`: logical accounting and limits, not kernel enforcement. |
| `supervisor.hpp` | `Supervisor`: domain/worker lifecycle state, failure reason and lifecycle event observation. |
| `execution_bindings.hpp` | `ExecutionBindings`: associate logical worker/context handles with execution lifetimes. |
| `backend_lifecycle.hpp` | `BackendLifecycleBridge`: correlate backend registration/state with logical lifecycle. |
| `message_admission.hpp` | `MessageAdmission`, `MessageAdmissionQueue`: exact directed-route policy, synchronous delivery, queued revalidation and bounded queue admission. |
| `multinode_message_admission.hpp` | `MultinodeSessionSource`, `MultinodeMessageAdmission`: verified-envelope/session identity and replay-aware policy integration. |

Create logical domains and worker handles through the same tree. Do not mix
handles between owners, or reuse invalidated generations. Bind execution and
message policy through trusted application configuration. Callback payloads
are borrowed for the invocation only; queue admission is not successful delivery.
The logical layer does not establish a kernel isolation or peer-authentication
boundary on its own. See [process lifecycle and callback rules](process.md).

## Optional process integration

| Header | Public role |
| --- | --- |
| `real_backend_integration.hpp` | `RealBackendIntegration`: owns real thread/process backends bound to the logical lifecycle; header exists in core but implementation requires process runtime. |
| `process_message_admission.hpp` | `ProcessMessageAdmission`, `ProcessPoolMessageAdmission`: real process IPC, session/slot checks and verified callback delivery. |
| `process_pool_admission.hpp` | `ProcessPoolAdmission`: explicit logical spawn admission and revocation. |
| `process_pool_domain_lifecycle.hpp` | `ProcessPoolDomainLifecycle`: coordinated subtree and bound pool teardown; synchronous callback drain. |
| `process_pool_supervisor.hpp` | `ProcessPoolSupervisor`: finite automatic replacement monitoring; see [restart policy](restart.md). |
| `linux_isolation.hpp` | `LinuxIsolation`, `IsolationPolicy`, `LaunchOptions`, `FdMapping`, `LaunchResult`: separate Linux kernel enforcement interface with explicit policy and availability decisions. |
| `native_cgroup_bootstrap.hpp` | `NativeCgroupBootstrap`: explicit startup transaction for an already delegated domain, before threads/children; no new authority. |
| `native_cgroup_owner_launch.hpp` | `OwnerLaunchAdapter`, `NativeCgroupOwnerLaunch`: owner-mediated report for a fixed authorized workload, not kernel attestation. |
| `native_cgroup_owner_socket.hpp` | `NativeCgroupOwnerSocket`: transport adapter to an explicitly trusted policy owner. |
| `native_cgroup_owner_server.hpp` | `NativeCgroupOwnerServer`, `OwnerLaunchOperation`: separate owner-side operation boundary. |

The external-owner deployment is frozen and unqualified. The existence of its
interfaces does not demonstrate independently granted authority, preserved
aggregate limits, or a supported deployment profile. See [operations](../operations.md).
Keep the referenced tree, supervisor, bridge, policy and process owners alive
for their adapters; stop the monitor before its owners are destroyed.

## Controlled application IPC during isolation launch (Linux, Process profile)

The optional fifth `launch()` argument maps explicitly authorized, already-open
IPC endpoints into the executable. It is not a Workers messaging protocol.
The four-argument overload still passes no nonstandard application FD.

```cpp
// Trusted host; isolation and running domain already exist.
// Include <Workers/Workers.hpp>, <sys/socket.h>, <unistd.h>.
int channel[2];
if (::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, channel) != 0)
    throw std::runtime_error("socketpair failed");

Workers::IsolationPolicy policy;
policy.enable_private_root();
policy.deny_network_egress();
policy.require(Workers::IsolationRestriction::seccomp_filter);
policy.allow_ipc_fd(3);

const auto result = isolation.launch(domain, policy, "/opt/app/verifier",
    {"--ipc-fd=3"}, Workers::LaunchOptions{
        .inherited_fds = {{.source = channel[1], .target = 3}}
    });
::close(channel[1]); // caller owns both original endpoints
if (result.status != Workers::IsolationLaunchStatus::enforced) {
    ::close(channel[0]);
    throw std::runtime_error("mandatory isolation not established");
}
// Application protocol on channel[0]; close it when finished and call
// isolation.stop(domain) to collect the managed child and owned resources.
```

The example is a fragment; use RAII for the caller's FDs in real code, including
exceptions, and check `stop()` results. Private-root currently requires an
appropriate static executable; no host library tree is implicitly exposed.
`seccomp_filter` alone is not a comprehensive syscall allowlist. The existing
`deny_syscall()` policy can select a supported denial independently.

- Default deny: `allow_ipc_fd(target)` explicitly replaces the strict
  `close_inherited_fds` requirement with `close_unlisted_fds`. A registered
  ancestor or domain with no allowed targets cannot be widened; a descendant
  may remove allowed targets or select strict closure. Both requirements in
  the same policy are rejected. The launch mapping may use a subset of the
  allowed target numbers. Targets must be unique and >= 3.
- Supported sources: anonymous pipes (read or write ends), connected
  AF_UNIX stream and seqpacket sockets. Named FIFOs, files, directories,
  unconnected/listening sockets, Internet sockets, datagram sockets and
  O_PATH handles are rejected. Anonymous-pipe classification needs a usable
  parent `/proc/self/fd`. The caller must keep each source open and stable
  until launch returns; the library snapshots it without changing its flags
  or taking ownership. The original source and peer remain caller-owned.
  The snapshot and mapping require available descriptor slots; resource or
  kernel failure is fail-closed. Cycles and identity mappings are supported.
- Nonstandard descriptors other than mapped targets are closed at exec;
  the internal status channel never becomes an application endpoint. A
  PID-namespace wrapper releases mapped endpoints and unrelated nonstandard
  descriptors so it does not retain IPC peers. Private-root still sanitizes
  standard descriptors; non-private profiles retain their legacy stdio
  behavior. Targets 0, 1 and 2 cannot be mapped through this interface.
- On success `LaunchResult::inherited_ipc_fds` lists the actual target numbers
  (sorted). With mappings, `enforced_restrictions` reports
  `close_unlisted_fds`, not `close_inherited_fds`. With no mappings, strict
  closure is reported (also when the policy permits unused exceptions).
  On failure there is no child PID or FD attestation. This is launch-time
  evidence, not ongoing monitoring or application protocol readiness.
- **Trust boundary:** a passed endpoint is an intentional capability across
  isolation. The caller must authorize the peer and protocol, including any
  data relay, proxying, or `SCM_RIGHTS` transfer of additional descriptors.
  The launcher does not filter IPC messages, prevent subsequent descriptor
  passing, or guarantee that the peer cannot access host files or networks.
  Network namespace isolation is not a claim of zero information flow when
  IPC is explicitly allowed. The mapping does not weaken the requested
  namespace, private-root, seccomp or cgroup setup; any failure rejects launch.

## TLS integration

`tls_authenticated_channel.hpp` (Linux, OpenSSL 3+) provides
`TlsAuthenticatedChannel`, `TlsChannelOptions` and `TlsSessionSource` for the
optional authenticated channel. The embedding application supplies trust and
identity mapping and owns its network lifecycle. Raw multinode TCP is not an
authenticated fallback. See [operations](../operations.md) and the existing
[distributed messaging example](../application_examples.md).


### TLS transport timeout configuration

`TlsChannelOptions::timeout.transport` overrides the existing handshake and
frame I/O budgets (both default to 2000 ms). Use `Workers::timeout::off` or
`0ms` to remove a budget, or a positive chrono duration to set one. Unset
members inherit the legacy values; negative, non-finite and out-of-range
structured durations are rejected. The legacy scalar fields still require
positive values when no structured override is supplied. Removing a timeout
can block indefinitely against an unresponsive peer; it does not disable
TLS certificate/SAN verification, protocol framing, peer failure handling,
or channel retirement. Prefer the structured form for new code.

## Isolated executable launch from a multithreaded host

`LinuxIsolation::launch()` (also `Workers::Isolation::launch()`) uses an internal
`posix_spawn` helper rather than executing C++ setup in a forked host child.
Active application threads and Workers pools need not be stopped. Calls on the
same isolation/supervisor instance are serialized; concurrent callers are
supported, not promised parallel kernel setup. The arbitrary C++ process-body
API is unchanged and still requires its documented single-threaded parent.

Deploy the matching `workers_isolation_launcher-1.0.0` executable beside the
loaded `libWorkers.so.1.0.0` in the Process profile library directory. The
library must be loaded via an absolute path (normal absolute loader search
results are sufficient). The library directory, helper, dynamic loader and
system libraries must be trusted, executable and protected from untrusted
modification. There is no PATH lookup or direct-fork fallback. The helper is
not a public executable API. A sealed memfd carries the same-build launch
configuration (maximum 8 MiB, maximum 1024 mapped descriptors); spawn actions
close all nonstandard descriptors except control slots and staged IPC sources.
The helper starts with an empty environment and default signal dispositions
and mask; the payload environment is restored before target exec. The host
must not concurrently mutate its environment, cwd, credentials, signal
reaping disposition, or borrowed FD sources during launch. Do not use
SIGCHLD auto-reaping or a competing child reaper. Non-private stdio is still
inherited; private-root stdio is sanitized. Signal defaults and an unblocked
mask are inherited by the payload, not the host's previous signal settings.

The parent acquires a pidfd and verifies mandatory cgroup membership before
releasing the helper's setup gate. The helper installs mandatory restrictions
and reports setup-ready followed by close-on-exec EOF; errors, missing ready
and timeouts reject the launch. The setup-status wait has a fixed five-second
internal deadline beginning immediately before spawn. This is not a hard
real-time bound on the whole call: lock acquisition, cgroup provisioning,
blocking kernel spawn/cleanup and scheduling are not independently bounded.
A timed-out helper is killed and reaped before return under normal kernel
operation. The result is launch-time enforcement evidence, not proof of
application readiness or continued liveness; use the application protocol for
readiness. The existing reserved-exit/pidfd check remains, not an infallible
proof against an asynchronous fatal signal in the final exec window.

The U18 release regression passed the six isolation IPC contracts, including
private-root plus delegated cgroup, active-host concurrency and setup timeout.
These are runtime tests; standalone installed examples and wider operational
qualification are separate. See [current evidence](../candidate_status.md).
