# Installed-library integration test (Linux and systemd)

**Scope note:** this documents an installed-library test fixture, not a dependency of ordinary Workers usage. Independent external-owner deployment is experimental and retained in the private work archive; see [current operations](operations.md) and [candidate status](candidate_status.md).

Workers is a C++ library, not an installed service daemon. A host application
owns peer-to-domain mapping, credentials, lifecycle, policy, storage, and its
network accept/connect loop. `ProcessWorker` and `ProcessPool` provide IPC and
supervision, **not** sandboxing. The separate `LinuxIsolation` API can enforce
specified mandatory kernel restrictions when its prerequisites are available.
See [API stability and ownership](public/stability.md). No raw TCP/MQTT
connector is an authenticated fallback. This guide is an operational starting
point, not a complete security policy or production-readiness guarantee.

## One-command deployment acceptance

From the repository on a supported Linux host, logged into a normal **nonroot**
user session with a functioning systemd user manager:

```sh
cmake --preset qualification
cmake --build --preset qualification --target deployment-check
```

Requirements: unified cgroup v2 with writable delegated `memory` and `pids`
controllers, permitted user/network namespace creation, seccomp, `/proc`,
systemd with transient user services, a C++20 compiler and static C/C++ runtime
libraries for the independent kernel probe, CMake >= 3.25, OpenSSL >= 3 (headers,
libraries and CLI), Bash and GNU coreutils. Build parallelism defaults to 16
(`WORKERS_QUALIFICATION_JOBS` accepts integers from 1 to 64 at CMake configure time). The example uses an
absolute installation path without whitespace or unit-specifier characters;
this is a limitation of the example unit generator, not of the library.

For the combined 29-check installed operational gate (including 16 security
configuration cases against the same install), use `audit-operational` as
documented in [operational acceptance](operational_acceptance.md). The
standalone `deployment-check` target below remains a 13-check smoke.

The runner makes a fresh combined Release install and builds an independent
consumer using `find_package(Workers CONFIG REQUIRED)`, `Workers::Workers` and
`Workers::process`. It provisions short-lived demo credentials, validates the
installed systemd unit, executes the installed loopback mTLS/FIFO and process
IPC smoke, checks seven exact negative cases (no timeout/crash may count as a
successful rejection), and repeats a valid transport startup. Finally it runs
an actual transient `Type=oneshot` delegated user service using the same
execution and resource properties as the supplied example unit. The service
must demonstrate real namespace, seccomp and cgroup observations, explicit
retirement, and successful transport; no unsupported kernel feature is a PASS.

No sudo, global service installation, manager reconfiguration, controller
permission change, external network listener, or persistent credential
provisioning is performed. The bootstrap moves only itself to a runner leaf
under its assigned scope/service cgroup; it must not move unrelated PIDs. A
positive run requires all 13 recorded checks. A host without the prerequisites
fails at the relevant stage; the runner never skips the delegated-service gate
and reports overall success. Every initialized run saves `summary.txt`, logs
and `build/deployment-reports/latest-summary.txt`. The transient unit has a
unique name, bounded startup/stop and `--collect`; its collection is verified
before success. The output is captured in
`delegated-service.log`. The ephemeral demo key directories under the report
are removed on normal shell exit, including failure; this is not secure erase
or a guarantee after SIGKILL or power loss.

This is a separate installed-consumer integration test.
The unchanged production coverage gate remains mandatory at full qualification;
the independent Release deployment build is not a coverage measurement.

## Manual installed smoke and example user unit

Choose an operator-owned, private prefix and credential directory, with simple
absolute paths. In this example `prefix` must not already contain an unrelated
application; adapt paths and use an isolated staging prefix for upgrades.

```sh
prefix="$HOME/.local/workers-smoke"
creds="$HOME/.config/workers-smoke/credentials"
cmake -S . -B build/deploy-library -DCMAKE_BUILD_TYPE=Release \
  -DWORKERS_ENABLE_PROCESS_RUNTIME=ON -DWORKERS_ENABLE_TLS=ON \
  -DWORKERS_BUILD_TESTS=OFF -DWORKERS_BUILD_PROCESS_TESTS=OFF \
  -DWORKERS_BUILD_STRESS=OFF -DWORKERS_BUILD_EXAMPLES=OFF \
  -DWORKERS_BUILD_BENCHMARKS=OFF -DWORKERS_FETCH_CATCH2=OFF \
  -DWORKERS_ENABLE_COVERAGE=OFF -DCMAKE_INSTALL_LIBDIR=lib \
  -DCMAKE_INSTALL_PREFIX="$prefix"
cmake --build build/deploy-library --parallel 2
cmake --install build/deploy-library
cmake -S tests/deployment -B build/deploy-consumer -DCMAKE_BUILD_TYPE=Release \
  -DWorkers_DIR="$prefix/lib/cmake/Workers" -DCMAKE_INSTALL_PREFIX="$prefix" \
  -DWORKERS_SMOKE_CREDENTIAL_DIR="$creds"
cmake --build build/deploy-consumer --parallel 2
cmake --install build/deploy-consumer
mkdir -p -m 700 "$(dirname "$creds")"
# Demo only; requires a NEW credential directory. Do not overwrite real keys.
./tests/deployment/provision_demo_credentials.sh "$creds"
systemd-analyze verify "$prefix/share/workers/deployment/workers-deployment-smoke.service"
mkdir -p "$HOME/.config/systemd/user"
# Install only if you have no existing unit with this name.
install -m 0644 "$prefix/share/workers/deployment/workers-deployment-smoke.service" \
  "$HOME/.config/systemd/user/workers-deployment-smoke.service"
systemctl --user daemon-reload
systemctl --user start workers-deployment-smoke.service
journalctl --user -u workers-deployment-smoke.service --no-pager -n 50
```

The supplied service is intentionally a **one-shot acceptance probe**, not a
long-running workload; inactive/dead after successful completion is expected.
The installed smoke uses a prefix-relative RPATH for the Workers shared library (Linux SONAME `libWorkers.so.1`); the
private echo/probe executables are demonstration fixtures, not an installed
public child-side IPC SDK. The unit is generated for the configured prefix;
regenerate it if the prefix or credential paths change. The manual installation
is optional and modifies only the operator's user-unit directory; the
one-command acceptance runner does not install a user unit. For a real service,
replace the smoke with the actual application and review its startup, shutdown,
readiness, credentials, logging and resource budgets with the operator.

### Delegation and limits

The example unit declares `Delegate=yes`, `KillMode=control-group`,
`NoNewPrivileges=yes`, `UMask=0077`, `MemoryMax=512M`, `TasksMax=128`,
`TimeoutStartSec=90s`, `TimeoutStopSec=15s`, and `Restart=no`. These are explicit
example settings, not measured production sizing. The bootstrap verifies a
nonroot writable delegated cgroup and confirms controller activation; the
smoke requires its explicit delegated-root argument via the existing
`WORKERS_TEST_DELEGATED_CGROUP_ROOT` bootstrap environment variable. This is a
smoke/test convention, not a public Workers configuration API. Actual host
applications must call `set_delegated_cgroup_root()` with an authorized root and
fail if it rejects the path. Do not create or chmod cgroups outside a manager's
delegation, or run the application as root to bypass missing delegation.

The probe registers its own mandatory 64 MiB/3-process cgroup limits, network
namespace and seccomp denial; attempts to weaken them are rejected before
launch. A statically linked independent child observes a different network
namespace and cgroup membership and receives EPERM from the denied syscall.
A live child is then inspected through actual `memory.max`/`pids.max` files;
physical and logical teardown and cgroup removal are verified. The unit's
outer resource limits remain independent. Kernel policy is never inferred
from mere configuration or successful logical domain creation. Distribution
security controls may reject namespaces; do not relax them just to turn a
failed smoke into PASS. `ProtectControlGroups=yes` and blanket namespace
restrictions can conflict with this delegation design. This profile does not
establish full private-root confinement or isolation of the separate IPC echo.

The transport example sets independent 2 s handshake and frame budgets;
ProcessWorker uses 2 s startup/request and 1 s shutdown budgets with a 4096 B
frame limit. Its FIFO has explicit pending count, route count and byte limits.
These are separate from kernel RSS and task limits. Tune real application
values from validated workload measurements; don't disable the security or
coverage gates. See [performance baseline](performance.md).

### Credentials and revocation

The loopback example requires `ca.pem`, `ca.crl.pem`, `client.pem`,
`client.key.pem`, `server.pem`, `server.key.pem` in an operator-controlled
directory. It accepts exact `client.example.test` and `server.example.test`
SANs and an explicit PEM trust anchor; it rejects missing CRL and unsafe key
permissions before transport. Demo provisioning also generates a revoked
client with the same SAN for the negative test. Keys are unencrypted because
this API does not prompt for passwords; regular files owned by the service user
and no group/other access are required by the smoke. Keep parent directories
private and trusted; the example does not protect against a hostile writer
racing credential path replacement. Never use bundled test keys or generated
`.example.test` demo identities in production, and do not retain the demo CA as
a real issuer. The seven-day demo issuer/CRL is local and temporary.

For production, provision each endpoint's own key and certificate chain via
your CA/secret-management procedure; keep issuer private keys outside the host.
Use actual authorized SANs in `TlsChannelOptions::expected_peer`; use
role-appropriate leaf EKUs, valid chains, a current CRL covering the verified
chain and an accurate host clock. A nonempty CRL path makes revocation checking
mandatory; the example never permits empty CRL configuration. Workers does not
automatically download or rotate certificates/CRLs. Load new credential material
into new authenticated sessions after validating it; retire old connections and
reestablish trusted bindings. Existing sessions are not retroactively checked
when a CRL file changes. Treat certificate revocation and logical capability
revocation separately; queued messages retain logical identity and must pass
policy at dispatch. Never silently retry a rejected sequence or fall back to
plaintext. Do not put keys, payloads, tokens or passwords in diagnostics.

### Failure, logs and recovery

Use `systemctl --user status workers-deployment-smoke.service` and
`journalctl --user -u workers-deployment-smoke.service` for the manual unit;
use the single summary and per-stage logs for the transient acceptance runner.
Investigate missing credentials, peer mismatch, revoked certificates, process
startup failure or cgroup/namespace/permission errors independently. For a
failed unit, correct prerequisites, validate the configuration again, then
`systemctl --user reset-failed workers-deployment-smoke.service` and
`systemctl --user start workers-deployment-smoke.service`. Do not reuse a
retired TLS stream or stale process generation. A fresh start must recreate
trusted logical bindings and credentials. Do not automatically replay denied
or uncertain IPC operations. On manual stop use
`systemctl --user stop workers-deployment-smoke.service`; the manager's
control-group kill policy is a backstop, not a substitute for application-level
orderly shutdown and reaping. Remove the sample user unit only after stopping
it and run `daemon-reload` again. The runner demonstrates normal shutdown and
recovery after rejected local starts, not arbitrary crash recovery or an
orphan-free proof under every interruption.

A successful deployment smoke does not replace full CTest, coverage/audit,
ASan/UBSan, TSan, stress, release install checks, or an application-specific
production security review.
