# Integrated Distributed Application (GREEN candidate)

Linux, C++20, CMake 3.25+, installed exact Workers 1.0.0 with both
`WORKERS_ENABLE_PROCESS_RUNTIME=ON` and `WORKERS_ENABLE_TLS=ON` (OpenSSL 3+).
The trusted host receives a real authenticated TCP/TLS request, verifies the
peer and route using the public runtime API, forwards the admitted binary body
to a real child via IPC and verifies its response. The application uses the
installed parent API and a repository-local legacy child peer.

```text
TLS client --> mTLS server / logical admission --> trusted host --> child IPC
                                                               <-- response
```

The default mode runs the single-job echo control. Pass one of these optional
arguments after the child executable:

| Mode | Verified behavior |
|---|---|
| `--workload` | Six authenticated square jobs, exactly one admitted copy and verified result each, round-robin across two real children, checksum 91. |
| `--recover` | Controlled child exit, periodic supervision, replacement PID/generation, stale binding denial and surviving sibling, then a new authenticated job. |
| `--revoke` | Two authenticated jobs queued; first forwarded and verified; pending and new jobs rejected after sender capability revocation. |
| `--shutdown` | Pool shutdown and ingress subtree stop, both handles invalidated and children reaped, stale bindings and new authenticated job rejected. |

The host captures authorized messages inside the admission callback, then
forwards only the validated job body outside the callback. Reply attribution
uses an explicit host binding per child slot. Child-supplied job, square, slot
and PID are checked; separate identity probes do not count as workload jobs.
The two-slot workload, sequential routing, two-second process timeouts and
five-second exit observation deadline are demonstration choices.
The test credentials contain public private keys and are for local testing only.
The endpoints are loopback in a single trusted parent, not multiple physical
hosts. No kernel sandbox, remote result acknowledgement or durable exactly-once
semantics is claimed. No sudo or delegated cgroup is needed.

```sh
cmake -S examples/applications/integrated_distributed_application -B build/integrated-demo \
  -DCMAKE_BUILD_TYPE=Release -DWorkers_DIR=/path/to/install/lib/cmake/Workers
cmake --build build/integrated-demo
build/integrated-demo/integrated_distributed_application tests/domain/tls_fixtures \
  build/integrated-demo/integrated_distributed_child
ctest --test-dir build/integrated-demo --output-on-failure
```

For the fresh installed-package regression suite, use the repository-root CMake
`audit-examples` target (configure with `cmake --preset qualification` first).
See [qualification status](../../../docs/candidate_status.md).
