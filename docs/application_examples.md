# Standalone Workers application examples (1.0.0)

Nine standalone applications demonstrate the documented APIs. Six ordinary installed suites have a shared 32-contract runner; delegated-kernel examples require a suitable host.

These nine source projects are independent CMake consumers under
`examples/applications/`. They are different from the small examples enabled by
`WORKERS_BUILD_EXAMPLES`. The latter option does not build these nine projects.
The six ordinary application suites passed 32/32 installed contracts;
the Secure Sandbox and Normal Secure Worker systemd examples have separate
Linux host evidence. See [verification status](candidate_status.md) for
accepted evidence and support boundaries.

## Choose an example

| Example and exact instructions | Package/features | Demonstrated behavior and limits |
| --- | --- | --- |
| [Parallel Task Processor](../examples/applications/parallel_task_processor/README.md) | Core | Thread tasks, exactly-once observation within the fixed demonstration, sticky routing and shutdown rejection. |
| [Process Worker Farm](../examples/applications/process_worker_farm/README.md) | Linux process | Child IPC, supervision, bounded restart and shutdown; no OS sandbox guarantee. |
| [Bounded Process Pipeline](../examples/applications/bounded_process_pipeline/README.md) | Linux process | One-slot backpressure, cooperative cancellation and recovery; separate policy-backed launch with actual kernel limit observations. |
| [Hierarchical Execution System](../examples/applications/hierarchical_execution_system/README.md) | Core | Logical domains, delegation, accounting, lifecycle and context binding; not kernel isolation. |
| [Distributed Messaging](../examples/applications/distributed_messaging/README.md) | Linux TLS, OpenSSL 3+ | Local loopback authenticated messaging, peer rejection, replay policy and revocation. |
| [Integrated Distributed Application](../examples/applications/integrated_distributed_application/README.md) | Linux process + TLS | Authenticated loopback ingress, logical admission and real child IPC; not a multi-host deployment or durable exactly-once guarantee. |
| [Secure Sandbox](../examples/applications/secure_sandbox/README.md) | Linux process; supported namespace/seccomp/cgroup configuration for relevant modes | Independent observations of kernel restrictions; not a general-purpose sandbox. |
| [Normal Secure Worker](../examples/applications/normal_secure_worker/README.md) | Linux process | Single binary; default mandatory resource policy needs an already authorized singleton. |
| [Normal Secure Worker (optional systemd packaging)](../examples/applications/normal_secure_worker_systemd/README.md) | Linux process, systemd user manager and authorized delegation | Ordinary installed launch of the fixed workload; no manual startup prefix, no implicit authority grant. |

## Build and run against an installed package

Use CMake 3.25+ and a C++20 compiler. Choose the required package features when
building Workers, then use an absolute path to the install prefix. For example,
with an existing installed core or combined package, from the repository root:

```sh
cmake -S examples/applications/parallel_task_processor -B build/demo-parallel \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=/path/to/workers/install
cmake --build build/demo-parallel
./build/demo-parallel/parallel_task_processor --tasks 8
```

The linked example READMEs specify exact arguments and prerequisites for the
other programs, including companion executables where applicable. The legacy request/reply companions use the checkout-only
[compatibility peer](child_channel.md); it is not an installed public child SDK. For TLS examples, the repository
fixture keys are public test-only credentials; never use them in deployment.

For the installed systemd packaging variant, see the
[ordinary launch guide](normal_secure_worker_usage.md). Keep its installed
`bin`, `lib`, and `libexec` layout intact. The direct and systemd-packaged
variants have the same executable name: use separate installation prefixes.
A build-tree launcher is not the installed entry point. Missing authority or
required kernel protection must produce a failure rather than a weaker launch.

## Maintainer verification (not routine application startup)

The five legacy nonsandbox suites have a separate fresh-install regression target:
`cmake --build --preset qualification --target installed-applications`. See
[candidate status](candidate_status.md) for current evidence. The sandbox and normal startup examples use separate kernel and coverage
contracts. These checks are not necessary for every application launch and do
not collectively qualify the still-open independent external policy owner.

For all six ordinary installed application suites, run the native
maintainer gate `cmake --build --preset qualification --target audit-examples` to build a single fresh
combined Release installation and validate all six suites (32 contracts).
The other three deployment examples have separate kernel/authority
prerequisites and are not represented as passing this gate.
