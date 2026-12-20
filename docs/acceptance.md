# Release qualification criteria

The following table maps the first-release requirements to regression contracts. The production baseline passed the six runtime qualification gates; see [verification status](candidate_status.md) for the versioned runtime, installed and ABI reference evidence.

| Criterion | Relevant regression / evidence | Disposition |
| --- | --- | --- |
| 1 Versioned readiness | `process_tests`, `child_channel_contract`, policy launch | Required regression |
| 2 Bounded correlated IPC | `ipc_limits_contract`, `ipc_edges_contract`, `bounded_admission_contract` | Required regression |
| 3 Multiple requests in flight | `pending_completion_contract`, `duplicate_completion_contract`, lifecycle stress | Required regression |
| 4 Crash contained and reported | `independent_exit_contract`, `active_exit_contract`, `restart_cause_contract` | Required regression |
| 5 Graceful and forced shutdown | `shutdown_escalation_contract`, `hard_stop_failure_contract` | Required regression |
| 6 Reap | `automatic_reap_contract`, `reap_recovery_contract`, `ownership_loss_contract` | Under exclusive ownership and OS progress prerequisites; no false success on ownership loss |
| 7 Distinct timeouts | `process_tests`, `timeout_action_contract`, `reap_deadline_contract` | Required regression |
| 8 Deny-by-default descriptors | `process_tests`, `fd_probe`, low-fd probe, configure-time closefrom requirement | Required regression |
| 9 Multithreaded parent | Lifecycle serialization/stress and [process contract](api/process.md) | Required regression; documented prerequisites |
| 10 Mandatory restrictions fail closed | policy launch/edge/malformed cases, existing namespace/private-root/cgroup contracts | Supported profiles only, independent authority unqualified |
| 11 Unit, sanitizer, stress gates | Six-gate runtime PASS, coverage 6919/6919 | Accepted runtime baseline; supplemental evidence separate |
| 12 Runnable generic lifecycle and IPC example | Installed `bounded_process_pipeline` legacy request/reply example (repository peer; not a public child API) | Installed example required |

Test identifiers are source basenames. Full qualification includes actual rendered documentation, four-mode candidate ABI inventory and installed API, sanitizer log validation, stress/soak, installed examples, operational controls, specialized coverage unions, benchmark and interpreter-free verification. The independent external authority track is not qualified.

The private historical replay and experimental external-owner work remain outside the public source tree. Their current host qualification is not claimed. The standard build, install, CTest, coverage, documentation and application tests do not require private fixtures.

## Required feature matrix

The optimized release gate now requires an MQTT-enabled build, all six MQTT
contracts (including a real broker and TLS/auth controls), all six execution
cgroup contracts, and no skipped CTest tests. The default production installs
remain MQTT-OFF. The release gate does not repeat those tests just to obtain
evidence; it validates the saved CTest log. The runtime matrix also requires MQTT-enabled
execution tests in the coverage, ASan/UBSan,
TSan runtime and stress regression gates. All five full CTest runs use the
same saved-log validator; the separate TSan kernel phase remains mandatory.
An MQTT-OFF coverage number is not coverage of the MQTT backend. The installed API/ABI gate checks the reviewed candidate header inventory,
fresh consumers, ELF epoch and provisional symbol capture.
The verified 1.0.0 ABI capture becomes the first official reference when
associated with the maintainer-approved release; a 0.4.0
binary swap is not supported. See [migration](migration_0_4_to_1_0.md) and
[ABI policy](public/stability.md).

## Sanitizer partition

TSan creates a runtime helper thread after threaded work. Positive
process-body forks require a quiescent single-threaded parent; the production
guard is unchanged. The mandatory unsanitized TSan companion phase includes
positive body/group starts, their cgroup/affinity contracts, and the four
standalone syscall-interposition fixtures not built with sanitizers. The
namespace/private-root and combined kernel tests remain mandatory. The
instrumented phase retains the explicit live-thread fork-rejection contract,
host affinity, executable affinity, domain executable cpuset, threaded
cpuset and MQTT. Both phases reject missing/skipped required tests.
ASan/UBSan retains positive body tests but excludes the four incompatible
interposition fixtures, which remain mandatory in Release, coverage, stress
and the TSan companion phase. The current exact inventories include standalone execution contracts. No unsanitized result is claimed as race-detector evidence.

## Supplemental release audit

The accepted runtime result is retained; production implementation and public API declarations
remain unchanged; two header comments were corrected during documentation review. The current native evidence validator uses the exact
baseline GCC/Linux qualification inventory (including the fetched cppdeps tests
and coverage-only targets), and the observed 6919 production-line denominator.
An alternate installed-dependency/compiler profile needs its own explicitly
reviewed inventory, not an automatic acceptance of missing tests. Historical evidence is not substituted for fresh test results.

Run the fresh supplemental checks without rebuilding the six runtime
gates:

```bash
cmake --preset qualification -DWORKERS_QUALIFICATION_JOBS=16
cmake --build --preset qualification --target release-audit
```

The runner checks documentation (real Doxygen rendering and installed HTML),
four-mode installed API/ABI (MQTT OFF), six ordinary installed application
suites (32 contracts), Secure Sandbox (six mandatory contracts in an
ordinary-user delegated scope), the existing performance baseline, the
four-mode MQTT-ON installed ABI/API gate, the focused installed lifecycle
gate and installed operational acceptance. It
creates one disposable manifest-only source/build copy per gate, archives
the evidence, and removes only its own copy. Existing build products and
qualification reports are not deleted. It reports fresh gate status even on
failure; an unsupported positive-kernel contract is not a pass. It requires
the build tools, supported ordinary-user kernel/session and dependencies on
the target host; a 4 GiB filesystem fit is not guaranteed by this new runner.

The report is `build/release-audit-reports/latest-summary.txt`; each run retains
its logs, per-gate evidence archives and machine-readable summary. Specific
gates may be selected by name. A passing selected run is not publication
authorization. ABI reference capture is a separate verified record. Private
historical tool replay, interpreter-free host qualification, additional benchmark
scaling and Git release provenance remain separate from this runner. See the
[verification status](candidate_status.md) for precise scope.

## MQTT-enabled installed distribution

The four-mode MQTT-OFF ABI/API audit remains unchanged (45 tests, including
local Git source integration). For installed packages that enable MQTT, run:

```bash
cmake --preset qualification -DWORKERS_QUALIFICATION_JOBS=16
cmake --build --preset qualification --target audit-abi-mqtt
```

This independently builds the four process/TLS combinations with MQTT ON and
requires 56 installed CTest passes: the 44 baseline installed-package tests
(excluding the separately qualified Git source case) plus 12 MQTT checks.
MQTT tests verify six exported factory overloads against the exact installed
ELF, registry/option contracts and actual binary/empty payload transfer over
plain and TLS connections. The disposable loopback broker is never installed
or enabled as a service. Candidate symbol and dependency inventories and
library hashes are saved without claiming a frozen ABI reference or rerunning
runtime qualification. See [qualification targets](../tests/qualification/README.md).


## Installed lifecycle qualification

```bash
cmake --preset qualification -DWORKERS_QUALIFICATION_JOBS=16
cmake --build --preset qualification --target audit-lifecycle
```

This separate gate performs 30 CTest contracts across two sequential clean
Release installs: four core and 26 combined process/TLS (MQTT disabled). It
checks real facade start/stop/restart, lazy initialization and recovery,
stale-generation rejection, pool ownership, exit-time drain and restoration
of process-local descriptor and task counts. The combined install checks
ordinary child execution, reaping and process-pool generations; focused
installed lifecycle, callback, startup/rollback, supervision and error-path
contracts cover both archive/shared link orders where applicable. Existing
fault-injection tests use test-side wrappers around the real installed code.
Reports preserve imported artifact identities and hashes, CTest logs, XML
and exact per-test result-group validation. The gate does not repeat the
ABI matrices, full runtime suite, MQTT transports or sanitizer qualification.


## Installed operational qualification

```bash
cmake --preset qualification -DWORKERS_QUALIFICATION_JOBS=16
cmake --build --preset qualification --target audit-operational
```

This gate builds one fresh combined process/TLS Release package (MQTT OFF),
then uses independently built installed smoke and security-configuration
consumers. It requires all 13 smoke checks and 16 configuration cases, with
seven exact negative exit/status checks, real loopback mutual TLS and replay
refusal, process IPC teardown, recovery, and mandatory kernel enforcement in
a bounded transient user service. It verifies the freshly installed ELF and
archive identities and confirms unit collection. See [operational acceptance](operational_acceptance.md)
for scope, prerequisites and evidence. No ABI matrix or previous gate is rerun
by this individual target.


## ABI reference capture

The accepted 101 installed ABI/API tests are separate from collecting the
reference. The complete eight-mode ABI capture passed and was independently
verified; see [verification status](candidate_status.md#abi-reference-and-provenance). The `abi-reference` target builds eight Release distributions
sequentially from the verified manifest (core, process, TLS, combined; each
with MQTT OFF and ON), captures their **actual installed files**, regular-file
hashes, symlinks, SONAME, exported symbols and ELF/loader/dependency inventory,
then compiles a GNU C++ layout probe against each exact installation. The probe
records the reviewed complete public-type inventory (sizes, alignments and
traits; representative template instantiations), compiler ABI macros, GCC
class/vtable data and DWARF member/base offsets. It does not construct Workers
objects, start a broker or repeat installed consumer/runtime tests. Raw CMake
caches, compile commands and SyError headers accompany the distributions.

```sh
cmake --preset qualification -DWORKERS_QUALIFICATION_JOBS=16 \
  -DWORKERS_ABI_REFERENCE_DIR="$HOME/Workers-1.0.0-abi-reference"
cmake --build --preset qualification --target abi-reference
```

The absolute output directory must be outside the source/build tree and on
persistent storage. `latest-summary.txt` names the successful per-run
`run-*-abi-reference.tar.gz` and its `.sha256` sidecar. Retain the archive and
sidecar privately; do not commit host logs or binaries to the source repo.
On error the fresh summary identifies the failed phase/mode, collector
stage and command; the runner cleans only its own scratch build. It preserves
the installed distribution and layout probe externally as soon as available,
so a post-build collector error does not discard those artifacts. GCC include
traces identify the actual Workers and SyError headers. This target currently requires
GNU C++ on Linux and the ordinary production build dependencies including
libmosquitto development headers/library; no running broker is needed.

The capture does not establish a general cross-toolchain or cross-version
ABI guarantee: it records one toolchain, architecture, dependency set and
reviewed template sample. Full binary compatibility requires additional
review of public declarations, inline/template behavior and exposed layouts.
The verified binary archive and source-build-input identity must be associated
with the maintainer-approved Git release to establish the official reference. A fresh capture does
not substitute for any qualification gate.
