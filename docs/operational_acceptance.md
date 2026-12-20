# Installed operational acceptance — v1.0.0

This supplemental installed-consumer gate passed 29/29 on the reviewed
release baseline. It is not general deployment or security certification. Use the existing Linux qualification driver:

```sh
cmake --preset qualification -DWORKERS_QUALIFICATION_JOBS=16
cmake --build --preset qualification --target audit-operational
```

`operational-acceptance` is an alias for this target. It does not rerun the
already separate ABI matrices, runtime qualification or installed lifecycle
contracts. The runner builds one clean combined process/TLS Release install
(MQTT OFF), then independently builds its two installed consumers.

| Contract | Required checks |
| --- | ---: |
| Installed security configuration (process, TLS and isolation) | 16 |
| Operational smoke (build, temporary credentials/CRL, unit, transport, seven refusals, recovery, real delegated oneshot) | 13 |
| Total | 29 |

The security configuration CTest records all 16 actual case outcomes, not a
mock. Process and TLS controls use real operations, and malformed isolation
configuration is rejected before setup using a fault sentinel. The smoke uses
fresh short-lived credentials and actual mutual TLS, FIFO delivery and replay
refusal, child request/reply IPC, seven specific nonzero rejection codes and
recovery. The transient delegated service must demonstrate actual mandatory
namespace, seccomp and cgroup enforcement, teardown and successful transport;
unit collection is verified. Neither absence of prerequisites nor a generic
nonzero/crash/timeout is evidence of successful security enforcement.

Requirements are a normal nonroot Linux user session, CMake >= 3.25, C++20,
OpenSSL 3, systemd user manager, writable delegated cgroup v2 with memory/pids
controllers, permitted user/network namespaces and seccomp. See [deployment
smoke](deployment.md). The user service is a bounded transient oneshot with
`--collect`; no installation of a user unit, sudo, host reconfiguration or
broker is performed. The runner removes its private demo credentials, and the
release-audit driver removes its manifest-only scratch tree. After an
unhandled kill or power loss, cleanup cannot be guaranteed; the manager's
configured service timeouts still bound normal service execution.

The current result is `build/release-audit-reports/latest-summary.txt`. The
per-run `operational-evidence.tar.gz` contains stage exits, exact result markers,
CTest logs/XML, import and linkage evidence and artifact hashes. Keep it with
the matching manifest. The independent evidence validator checks current raw
logs and stage inventories, not a stale latest-report verdict. ANSI SGR color
sequences are normalized for exact result checks; raw logs are retained, and
unsupported escape sequences are rejected. The runner reports its summary to
the original output even if a redirected stage fails. The historical
summary fixture is retained separately as a synthetic orchestration control,
not as host acceptance.

## Security and operations boundary

- Use [public API and ownership contracts](public/stability.md); recompile
  consumers with matching headers/libraries. No blanket ABI promise.
- Logical capabilities, process IPC and physical Linux isolation are separate
  mechanisms. The application must configure mandatory isolation, validate
  delegation and coordinate physical/logical shutdown. Missing protection is
  a failure; the sample IPC echo is not a sandboxed application.
- Use operator-owned peer mappings and trusted credential directories, a real
  CA/CRL lifecycle and separate deployment credentials. The example's keys are
  demo-only. Raw TCP/MQTT is not an authenticated fallback.
- Replay history is in memory; no durable remote acknowledgement, automatic
  reconnect, cross-host routing or exactly-once delivery promise. Queue
  acceptance is not delivery. Byte budgets are not total RSS limits.
- Callbacks and owner lifetime require documented coordination; deadlines
  bound network I/O, not callback execution or hard real-time scheduling.
  No general deadlock-freedom, persistent OOM recovery or full allocator-fault
  coverage claim. See the [ownership contract](public/stability.md).
- The supplied systemd unit is an acceptance oneshot, not an application
  daemon. Review actual workload privilege, network exposure, restart,
  shutdown, resource limits and observability before deployment.

## Regression checklist and gate separation

| Trigger | Required evidence |
| --- | --- |
| Production behavior change | Genuine Catch2 RED/GREEN as applicable; full 100% executable line coverage and missing-gcda audit; retain existing tests |
| Installed interface, exports or packaging change | Fresh four-mode installed API matrix; audit header/API changes and recompile consumers |
| Credential, isolation or deployment change | Complete real deployment acceptance, negative cases and recovery |
| Performance-sensitive change | Repeat [baseline](performance.md) and compare like-for-like raw samples; no invented speed threshold |
| Integrated operational checkpoint | Current 29-check installed operational report from the CMake target |
| Milestone/release candidate | Full qualification including coverage, ASan/UBSan, TSan, stress-smoke (2), stress-soak (at least 30) and optimized Release/consumers; archive exact evidence |

The current runtime baseline and outstanding fresh installed-consumer checks
are recorded in [candidate status](candidate_status.md). This operational
report cannot substitute for full qualification or authorize a release tag.
