# CMake qualification targets

From the repository root on the documented Linux host:

```bash
cmake --preset qualification -DWORKERS_QUALIFICATION_JOBS=16
cmake --build --preset qualification --target qualification-all
```

The driver is independent of every generated gate build directory. It does not
fetch a dependency until a gate actually needs it. The targets invoke the
existing internal contracts, preserving failure exit codes and saved logs.

| Target | Purpose |
| --- | --- |
| qualification-all | Six runtime gates, then all eight supplemental release-audit gates, sequentially |
| qualification | Coverage, ASan/UBSan, TSan, stress-smoke, stress-soak and Release |
| coverage | Full Linux production line coverage and missing-gcda audit |
| sanitize | ASan/UBSan with leak detection |
| tsan | TSan and required kernel companion tests |
| stress-smoke, stress-soak, stress | Two repetitions or configured soak (stress aliases soak) |
| release-qualification | Optimized library and installed consumers |
| release-audit | Supplemental documentation, ABI/API (MQTT OFF and ON), examples, sandbox, performance, installed lifecycle and operations |
| audit-documentation, audit-abi-api, audit-abi-mqtt, audit-examples, audit-sandbox, audit-performance, audit-lifecycle, audit-operational | Individual supplemental gates |
| abi-reference | Capture eight installed distributions and ABI metadata outside the source tree (no qualification rerun) |
| release-environment | Read-only diagnostic preflight |
| native-dependencies | Static dependency and source inventory |
| operational-acceptance | Alias for audit-operational |
| installed-applications, deployment-check | Optional standalone installed-consumer/smoke contracts |
| normal-secure-worker-systemd | Focused host integration contract |
| cpuset-check, mqtt-check | Focused checks against a configured, existing test build |


Configure the driver with the following CMake cache variables:

- `WORKERS_QUALIFICATION_JOBS`: 1–64; default 16.
- `WORKERS_QUALIFICATION_SOAK_ITERATIONS`: 30–1000; default 30.
- `WORKERS_QUALIFICATION_COMPACT`: ON by default; keep logs and discard completed gate build trees.
- `WORKERS_QUALIFICATION_CLEAN`: OFF by default; enable to start individual gates clean.
- `WORKERS_QUALIFICATION_AUDIT_GATES`: `all` or a quoted semicolon-separated list
  (documentation;abi-api;examples;sandbox;performance;abi-mqtt;lifecycle;operational).
- `WORKERS_QUALIFICATION_TEST_BUILD_DIR`: existing build for focused tests; default build/coverage.

Full-run results remain under `build/qualification-reports/` and
`build/release-audit-reports/`, including timestamped summaries and logs.
Compact mode never discards those reports. Individual gate output remains in
its documented evidence directory. Existing host and dependency requirements,
including delegated cgroup prerequisites, remain unchanged. Internal shell
and native files in this directory are implementation details, not the user API.

The `audit-abi-mqtt` gate independently builds the four process/TLS combinations
with MQTT enabled. It reuses the already-qualified MQTT-OFF local Git test
as separate evidence (does not rerun Git FetchContent). The 56 installed CTest
contracts include the 44 common installed contracts plus three MQTT tests per
mode: exact library/factory resolution, plain and TLS binary/empty delivery.
Required: installed libmosquitto development files (>=2.0), mosquitto,
mosquitto_passwd and openssl executables. No broker service, system configuration
or package installation is performed. The existing broker harness uses private
loopback ports and temporary test credentials, stopping its owned processes
and removing its files on normal completion, failure or handled interruption.
The candidate symbols, ELF dependencies, binary hashes and exact CTest evidence
are archived; a passing candidate gate is not a frozen released ABI reference.

The `audit-lifecycle` gate builds two fresh Release installs (core and combined
process/TLS, both MQTT OFF) sequentially. Four public facade contracts per
mode cover explicit and lazy initialization, generations, idempotent stop,
owned/handled threads, pool restart, process-local file descriptors and kernel
tasks, and implicit exit-time drain. The combined package adds two ordinary
process worker/pool contracts using real children and non-consuming `waitid`
checks, plus 20 existing focused installed process tests (17 lifecycle suites,
three reverse shared/archive link-order variants). Their test-only peer and
fault-injection wrappers exercise real installed code. The exact CTest and
per-test result-group inventories must pass: 4 core + 26 combined = 30.
No broker, system service or delegated cgroup is needed. This is not a new
sanitizer run or TLS/network transport lifecycle qualification.

The `audit-operational` gate (also `operational-acceptance`) uses one fresh
combined process/TLS Release install with MQTT OFF. It independently builds
both installed smoke and security configuration consumers, validates 16
configuration cases and all 13 operational smoke checks (29 total), including
fresh mutual-authentication credentials, replay refusal, child IPC, seven
exact negative outcomes, recovery, and a real transient delegated user
oneshot with kernel enforcement. It verifies exact shared/static imported
artifacts, actual loader resolution and per-stage outcomes and confirms the
transient service has been collected. It archives the current logs and hashes
and removes only disposable source/build copies and test credentials. No
sudo, broker, persistent unit, global service installation, or independent
external-owner application is required or qualified. The previously accepted
ABI and lifecycle gates are not rerun by this target.


`WORKERS_ABI_REFERENCE_DIR` must be an absolute persistent directory outside
this repository when invoking `abi-reference`. See the
[ABI reference capture contract](../../docs/acceptance.md#abi-reference-capture).
The capture does not launch MQTT brokers or rerun CTest. The synthetic
`tests/release/abi_reference_capture_contract.sh` checks archive orchestration,
fail-closed layout/dependency validation and cleanup, not host qualification.
