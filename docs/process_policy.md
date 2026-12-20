# Policy-backed process worker

> The policy wrapper requires explicit `ProcessSpec::legacy_request_reply = true`. Standalone isolation remains separate; no unsupported isolation request is silently downgraded.

**Scope:** see [support status](candidate_status.md). This guide describes the supported subset, not a general sandbox.

`PolicyProcessWorker` is an opt-in Linux process IPC worker with an explicit
resource/sandbox policy. It is not a service, new privilege acquisition system,
or general-purpose sandbox. The existing `ProcessWorker`, `ConfiguredProcessWorker`,
`CooperativeProcessWorker`, `ProcessPool` and `LinuxIsolation` APIs remain available.
The separate LinuxIsolation policy and its delegated-cgroup/namespace guarantees
are not implied by this API, and are not changed by it.

## Installed use

Use `Workers::process` and the exported installed executable target
`Workers::policy_launcher`. Pass the absolute path of the launcher to the
application (for example via a CMake-generated configuration value using
`$<TARGET_FILE:Workers::policy_launcher>`). The target application must also have
an absolute executable path and implement the existing basic legacy request/reply
READY/request/reply contract. The launcher is part of the optional process
runtime install, not a resident process or privileged deployment dependency.

```cpp
#include <Workers/process/policy_process_worker.hpp>
using namespace Workers::process;

ProcessSpec spec;
spec.executable = "/absolute/path/to/your-worker";
spec.legacy_request_reply = true;
IpcLimits ipc;
ProcessPolicy policy;
policy.resources.open_files = 64;
policy.resources.cpu_seconds = 120;
policy.sandbox.prevent_privilege_gain = true;
PolicyProcessWorker worker(std::move(spec), ipc, policy, trusted_launcher_path);
const Status started = worker.start();
// Check started before request(); use shutdown() to end the owned session.
```

## Supported intent and limits

| Intent | Implementation / disposition |
|---|---|
| `address_space_bytes` | Linux `RLIMIT_AS`, not RSS or aggregate memory |
| `cpu_seconds` | Linux `RLIMIT_CPU`, CPU time not wall-clock |
| `open_files` | Linux `RLIMIT_NOFILE`, minimum configured value 4 for the IPC FD |
| `core_bytes` | Linux `RLIMIT_CORE`, not a guarantee against externally configured piped core collectors |
| `prevent_privilege_gain` | Linux `no_new_privs`, not existing UID/GID/capability dropping |
| `process_count` | Unsupported, per-user RLIMIT_NPROC is not an aggregate per-worker quota |
| network, filesystem, existing privilege dropping, syscall or namespace restriction | Unsupported through this initial IPC backend; no fallback |

Every nonempty supported resource value is an upper bound on the inherited
soft and hard limit. An inherited stricter bound is never raised. CPU and AS
must be nonzero; core can be zero. A requested unsupported property returns
`unsupported_feature` before spawn. Invalid bounds or malformed public
configuration return an explicit error. An OS setup failure, missing helper,
malformed setup acknowledgement, exec/READY failure or deadline cannot publish a
running worker. The existing synchronous failed-startup reap path owns cleanup.
Resource limits describe the actual kernel launch-time bounds: a target with
existing privileges capable of raising limits is not confined by them. This is
not a claim of security against arbitrary privileged/malicious applications.
For a required filesystem/network/seccomp/namespace/cgroup enforcement profile,
use the separately supported LinuxIsolation deployment path, not this API.

## Parent and launch contract

The caller must trust the launcher binary, installation directory, system
loader/libraries and working directory. Absolute paths are not authenticity
attestation. The launcher runs without the target environment, and receives a
private, versioned configuration over the existing runtime socket (maximum
64 KiB, at most 1024 target argument/environment entries). Target environment
entries, including loader settings, become active only at target exec after
successful setup. No target arguments/environment values are logged or placed
on the helper command line. The caller must not concurrently mutate `environ`
while startup snapshots inherited environment entries. The same waitable-child
and independent child-reaping contract as ProcessWorker applies.

The parent uses the existing `posix_spawn` descriptor file actions: runtime
endpoint FD 3 and configured stdio only, close unrelated descriptors. No user
code is executed between parent fork/spawn and launcher exec. The single-purpose
helper applies policy then execs the target **in the same PID**. The parent
owns exactly one child; no second lifecycle owner or external authority is
introduced. Setup acknowledgement and target READY share the existing startup
deadline; failed-startup cleanup retains the synchronous ownership rule.
The private setup exchange is not delivered to the application. Normal worker
framing and admission are unchanged. This first wrapper uses the basic
legacy READY handshake, hard cancellation and configurable timeout action;
policy + cooperative cancellation or policy-backed pools are not implied.

## Evidence and scope

The production launcher is included in the coverage and missing-gcda
inventories. The installed API matrix exercises both library link orders.
See [current evidence](candidate_status.md) for measured runtime qualification
and accepted installed API/ABI checks.
