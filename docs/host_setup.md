# Qualification host setup

The full Linux qualification requires an ordinary user, a compatible C++20
compiler, GCC/gcov, CMake 3.25+, build tools, Git, pkg-config, Catch2 v3,
OpenSSL 3+ development files, libmosquitto 2+ development files, the
mosquitto broker and mosquitto_passwd, libxml2/zlib and Doxygen for the
additional native/report and documentation controls. See
[configuration](configuration.md) for production build requirements.

On a systemd user session with authorized delegation, the runtime runner can
create disposable fixtures automatically. Never use production cgroups for
the tests or run the qualification as root. The host must permit the required
user, network and mount namespaces, seccomp, process execution and cgroup v2
controllers. Unsupported mandatory enforcement is a failed qualification,
not a skip.

```bash
cmake --preset qualification -DWORKERS_QUALIFICATION_JOBS=16
cmake --build --preset qualification --target qualification
```

The runner accepts 1–64 build jobs, retains evidence, and cleans disposable
build trees between gates in compact mode. Full runtime qualification uses
the real MQTT broker and all mandatory kernel cases. If using a local Catch2
checkout instead of the default pinned tag, set WORKERS_R03_CATCH2_SOURCE to
the verified source. For TSan on a host requiring an instrumented OpenSSL
dependency, set WORKERS_TSAN_OPENSSL_ROOT to the separately verified
instrumented installation. Do not suppress sanitizer diagnostics.

For pre-provisioned disposable cgroup fixtures, the [configuration](configuration.md)
and [testing](testing.md) guides and the read-only qualification preflight
describe the supported topology. The preflight currently also checks for the maintainer-only historical
evidence fixture directory (`WORKERS_QUALIFICATION_DATA`) and reports BLOCKED
if it is missing. This legacy diagnostic check does not apply to the public
`qualification` or `qualification-all` targets; no private fixture is required
for those targets. The preflight probes installed SyError and Catch2 (or an
explicit local Catch2 checkout), not the network dependency bootstrap path.

```bash
cmake --preset qualification
cmake --build --preset qualification --target release-environment
```

This preflight does not install dependencies, add privileges, fetch source
or run the full qualification. See [acceptance](acceptance.md) for the
independently required additional checks.

## Explicit disposable fixture configuration

For the externally provided fixture route, the following variables describe the required topology. Automatic qualification instead provisions its own fixtures.

| Variable | Required fixture |
| --- | --- |
| `WORKERS_TEST_DELEGATED_CGROUP_ROOT` | Empty delegated domain parent with memory/pids enabled; caller in its permitted runner topology |
| `WORKERS_TEST_BODY_CGROUP` | External writable domain leaf, outside caller's membership, with finite memory.max and cpu.max |
| `WORKERS_TEST_BODY_MEMORY_BYTES` | Exact positive memory.max in bytes |
| `WORKERS_TEST_BODY_CPU_QUOTA_US` | Exact positive cpu.max quota, period 100000 us |
| `WORKERS_TEST_MANAGED_CGROUP_PARENT` | Writable domain parent with memory, cpu, pids enabled |
| `WORKERS_TEST_THREADED_CGROUP` | Writable threaded leaf in caller's threaded resource domain, caller initially outside leaf |
| `WORKERS_TEST_THREADED_CPU_QUOTA_US` | Exact positive cpu.max quota, period 100000 us |
| `WORKERS_TEST_CPUSET_PARENT` | Writable domain parent with cpuset enabled and a nonempty effective CPU set |
| `WORKERS_TEST_THREADED_CPUSET_PARENT` | Writable threaded parent with cpuset enabled, same threaded domain as caller |
| `WORKERS_TEST_MQTT_THREADED_PARENT` | Writable threaded cpuset parent, effective mask intersects caller's allowed CPUs |
| `WORKERS_TEST_MANAGED_THREADED_PARENT` | Optional threaded parent with cpu enabled; selects the managed branch of the threaded contract |

A cpuset fixture must provide an eligible CPU and a distinct excluded CPU inside CPU_SETSIZE. Fixture visibility is not proof of actual enforcement.
