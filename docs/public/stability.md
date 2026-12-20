# Public API, compatibility and ownership

## Release posture

Workers 1.0.0 defines Linux ABI epoch 1, not a blanket ABI freeze.
Everything installed under `include/Workers/` is public
unless explicitly marked internal; public does not mean ABI-stable. Stable
source contracts are the compatibility baseline for 1.x; experimental
interfaces can evolve with documented migration requirements. The installed
child-side compatibility peer is not a public interface. See [migration](../migration_0_4_to_1_0.md)
and [verification status](../candidate_status.md).

| Surface | v1.0 classification | Installed feature |
| --- | --- | --- |
| `Workers.hpp`, `execution/*` | Development-stage direct API and advanced component contracts; subject to change before release | Core |
| `queue/*`, `worker/*` | Stable source API: documented queue, task submission, shutdown and affinity contracts | Core |
| `multinode/*` | Public connector/factory/registry extension contracts; experimental optional transport implementations | Core headers; backend availability depends on build flags |
| `config.hpp`, `export.hpp`, `doxygen_groups.hpp` | Public build/documentation support, not runtime extension points | Core |
| `runtime/domain_*`, `runtime/supervisor.hpp`, `runtime/execution_bindings.hpp`, `runtime/backend_lifecycle.hpp` | Experimental public runtime contracts | Core |
| `runtime/message_admission.hpp`, `runtime/multinode_message_admission.hpp` | Experimental public trusted-host policy interfaces | Core |
| `runtime/real_backend_integration.hpp` | Experimental public integration interface | Header in core; implementation requires process runtime |
| `process/*`, `runtime/linux_isolation.hpp`, `runtime/native_cgroup_bootstrap.hpp`, `runtime/process_message_admission.hpp`, `runtime/process_pool_*` | Experimental public Linux process/isolation interfaces | Process runtime |
| `runtime/native_cgroup_owner_*` | Experimental public declarations; independent external-owner deployment is not qualified | Process runtime |
| `runtime/tls_authenticated_channel.hpp` | Experimental public Linux/OpenSSL TLS interface | TLS |

Internal implementation includes `src/**`, test utilities under `tests/**`,
private members, and any symbol explicitly documented as `@ingroup
WorkersInternal`. Incidental exported STL/template/private implementation
symbols are not public API promises. Never depend on internal object layouts,
protocol implementation headers, or test hooks.

## Installed configuration contract

Use CMake 3.25+ and C++20 with a compatible compiler and standard library.
For consumers of an installed package:

```cmake
find_package(Workers CONFIG REQUIRED)
target_link_libraries(my_app PRIVATE Workers::Workers)
# Only for a package built with WORKERS_ENABLE_PROCESS_RUNTIME=ON:
# target_link_libraries(my_app PRIVATE Workers::process)
```

The stable core target is `Workers::Workers`, in both the build tree and
installed package. Both `Workers::process` (documented name) and
`Workers::workers_process` (historical installed name) refer to the same static
process archive when the optional process runtime is enabled. Neither process
target is present when disabled. Historical unqualified build targets `Workers`
and `workers_process` remain available in the source build. TLS
is part of the shared core library when enabled, not a separate consumer
target. Use the public feature macros from the imported core target; do not
manually advertise features absent from the installed library.

The four-mode installed API/ABI matrix exercises four fresh Linux Release installs (core,
process, TLS, combined), default multinode/TCP, MQTT disabled. The process
runtime requires `posix_spawn_file_actions_addclosefrom_np`; TLS requires
OpenSSL 3. Header inclusion does not attest optional implementation
availability or kernel support. This matrix covers the tested Linux configurations only; MQTT-enabled installed
packages, kernel enforcement and other toolchain combinations require separate evidence.


## Linux shared-library ABI epoch and version-neutral integration

The initial Linux ELF ABI epoch is **1**. The CMake target has `VERSION` equal
to the project version and `SOVERSION` equal to 1. A v1.0.0 install has this
chain (in its configured library directory):

```text
libWorkers.so -> libWorkers.so.1 -> libWorkers.so.1.0.0
```

The last entry is the real ELF file; its SONAME and newly linked consumers'
NEEDED entry are `libWorkers.so.1`. CMake generates the links. A consumer does
not need the real filename or a version-specific linker flag. For source
consumption, use `FetchContent_MakeAvailable(Workers)` with the repository and
ref of your choice, then link `Workers::Workers` (or `Workers::process` if
enabled). A local Git `main` fixture without tags exercises the same target
names. `main` is allowed, but pin a release tag or exact commit for repeatable
production builds. `find_package(Workers CONFIG REQUIRED)` also remains valid
without a version argument. CMake's existing `SameMajorVersion` package
selection policy is a version-selection rule, not evidence of ABI compatibility.

Direct `-lWorkers` and `dlopen("libWorkers.so", RTLD_NOW | RTLD_LOCAL)` work
when the linker symlink is installed and the loader can locate the library.
At runtime configure the loader search path or application RUNPATH appropriately;
a source checkout alone does not install a library. Runtime-only deployments
need the SONAME link and actual library; direct linking and unversioned dlopen
also need the development linker name. Use matching build options, toolchain,
headers, standard library and dependency ABIs. CMake carries the public feature
macros; direct consumers are responsible for matching them.

**Compatibility decision:** neither 0.4.0 nor an unreleased internal
candidate is a binary compatibility reference for 1.0.0. Applications and
all dependent translation units must be rebuilt with matching 1.0.0 headers,
features and libraries. Source compatibility is preserved where practical;
see [migration](../migration_0_4_to_1_0.md) for intentional changes.

The first official epoch-1 ABI reference is the verified 1.0.0 distribution
associated with the maintainer-approved Git release, not an arbitrary development
ZIP. Retain the release identity,
public headers, ELF SONAME and symbol/dependency inventories, exposed type
layouts and toolchain/feature configuration for the supported distributions.
Future compatible releases must compare against that immutable reference and
review source/inline/template and layout changes; symbol retention alone is
not an ABI proof. The candidate header manifest in `tests/compat/fixtures/`
is an explicit reviewed snapshot, not an automatic rebaseline or a released
ABI guarantee. The CMake `audit-abi-api` target checks four MQTT-OFF installed
configurations with freshly compiled consumers and saves candidate symbol
inventories. It does not load historical binaries. The separate `audit-abi-mqtt`
target checks four MQTT-ON installed configurations and real loopback transport;
both installed ABI matrices passed (101 tests total). The separate
`audit-lifecycle` target checks installed facade and process lifecycle
contracts (30/30 passed). The
separate `audit-operational` target checks installed security configuration
and the real transient service smoke (29/29 passed). The `abi-reference` CMake target
captures eight fresh Release distributions, their checksums, symbol/ELF and
linkage inventories, compiler and feature metadata, a reviewed public-type
size/alignment inventory, GCC class/vtable dumps and DWARF member/base layout
information. See [reference capture](../acceptance.md#abi-reference-capture).
The eight-mode reference capture passed and was verified against the actual
installed and layout-probe ELFs. See [verification status](../candidate_status.md#abi-reference-and-provenance).
Capture is not authorization to tag the release.

The new ABI epoch is not a guarantee of arbitrary 1.x binary interchangeability.
Preserve the audited ABI for compatible upgrades within an epoch; review
exported symbols, exposed layouts, inline/template behavior and dependencies
before a release. If an incompatible ABI change is accepted, explicitly revise
the ABI epoch and packaging/migration policy. Pre-1.0 binaries may still name
`libWorkers.so`; rebuild them rather than relying on a symlink to promise
compatibility. Do not mix static process archives from different builds.

## Ownership, errors and concurrency

The precise contracts in the public headers take precedence over this overview.

| Surface | Required caller contract |
| --- | --- |
| Queue/thread pool | Coordinate owner lifetime, shutdown and outstanding work; do not access destroyed objects. Observe the queue result/stop and pool submission/close contracts. |
| Domain tree, supervisor and bindings | Keep referenced owners alive; use live generation-aware handles from the same owner. Logical capabilities are not OS credentials. |
| MessageAdmission / MessageAdmissionQueue | Trusted host configures exact directed routes and binds logical identities. Callbacks borrow data only for the invocation. False/denied means no successful delivery; callback exceptions propagate. Queue insertion is not delivery; dispatch rechecks policy and consumes denied items. |
| ProcessWorker / ProcessPool | Own their children; use status/response error codes. Concurrent requests share a correlated channel; lifecycle and callback rules differ from arbitrary concurrent method use. Shut down through the bound owner and never reuse stale slot generations. Exceptions may still occur; persistent OOM recovery is not guaranteed. |
| Process admission / managed pool lifecycle | Referenced tree, session, pool, admission facade and supervisor must outlive adapters. Check live policy before IPC and again before dispatch; already admitted IPC cannot be cancelled by revocation. Managed teardown drains supported callbacks; direct independently bound starts/monitor controls remain host-coordinated. |
| MultinodeSessionSource / admission | Trusted transport supplies verified evidence; host binds peer/session to local identities. Source is noncopyable/nonmovable; keep it alive across adapter replacement. Single-flight admission rejects busy/reentrant calls without consuming records. Direct receive and lifetime are host-coordinated. Verified bound sequences are consumed even on logical denial/callback exception. |
| TLS channel / source | Authenticate a connected TCP socket; channel owns a CLOEXEC duplicate while the original is host-owned. Shared socket becomes nonblocking; no concurrent raw I/O/shutdown or flag mutation. Terminal failure retires the stream. Serialize direct I/O/status/lifetime; no plaintext fallback. Positive handshake and frame budgets cover I/O, not callback execution or credential loading. Avoid independent SIGPIPE injection into the TLS I/O thread. |
| LinuxIsolation | Host supplies valid mandatory policy and delegated kernel resources; policy declarations and probes are not enforcement evidence. Own and ancestor restrictions must be preserved or narrowed. Explicit IPC FD mappings are opt-in capabilities; only authorized targets and supported IPC types cross exec. Caller owns sources and peer trust; scoped closure is attested separately. Coordinate physical teardown with logical invalidation; unsupported mandatory protections fail closed. |

Configuration strings that cross a POSIX or OpenSSL C-string boundary must
not contain embedded NUL. Process specifications reject them as invalid
configuration; TLS credential paths reject authentication before socket changes;
isolation policy/launch/delegation reject malformed paths or arguments. Binary
message payloads remain length-aware. This does not make path resolution immune
to concurrent filesystem changes. Host coordinates process reaping and signals;
no unrelated waiters or process-group interference. The isolated executable launcher uses a fresh spawn helper and supports active
host threads under the [isolation launch contract](../api/runtime.md). The host
must keep environment, cwd, credentials, signal/reaping disposition and borrowed
FDs stable during launch. Arbitrary C++ process bodies still require a
quiescent single-threaded parent. Numeric PID/group teardown is not a guarantee
under external reaping or PID reuse.

Callback reservation ordering is part of the API contract: tree admission
precedes process delivery or pool lifecycle reservation. The implementation releases the
physical mutexes before invoking application callbacks; the logical reservations
still serialize delivery and protect lifecycle retirement. Same-tree invalidation
from a callback and same-session/pool unsupported reentrant shutdown are refused.
Pool read-only queries and queue insertion need not drain a callback. Callbacks
must not wait for another thread that needs the reservation to drain, join a
blocked monitor, or form cyclic dependencies across trees/sessions. No general deadlock-freedom,
real-time bound, global memory cap, remote delivery ACK or automatic reconnect
is promised. Queue and replay byte budgets account for retained logical bytes,
not full allocator overhead or RSS.

## Extension points and further reading

Prefer `Workers::Multinode::Connector`, `Workers::Multinode::ConnectorFactory<Options>`
and `try_get_worker(id)` / `submit_to(handle, ...)` for sticky scheduling.
See the [API index](../api/namespace_workers.md), [getting started](../getting_started.md),
[process runtime](../process_runtime.md) and [internal overview](../internal/overview.md).

### Native cgroup bootstrap

`NativeCgroupBootstrap` is an additive experimental Linux process-enabled API in the Workers shared library. Explicit startup transaction in an already authorized, fresh exclusive singleton scope only; no automatic privilege acquisition or shell dependency. Call before threads/children, close after worker removal, check returned errno and cleanup status. Runtime contracts are included in Linux qualification; standalone example and external-owner qualification remain separate.
