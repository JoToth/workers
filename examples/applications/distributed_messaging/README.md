# Distributed Messaging (accepted)

Linux, C++20, CMake 3.25+, installed exact Workers 1.0.0 with
`WORKERS_ENABLE_TLS=ON` (OpenSSL 3+). No private headers or external broker.
Two endpoints on a real loopback TCP connection, ephemeral port; concurrent
TLS handshakes, exact configured DNS SAN names and local session identities.
A trusted host maps the verified client principal to a logical sender worker
and an allowed directed route. Channel access is serialized per endpoint.

**Test-only credentials:** the repository TLS fixtures contain public private
keys; never use them outside a local demonstration/test. The application
accepts the fixture directory explicitly; fixtures are not installed with
Workers. No external network service or privileged port is needed.

```sh
cmake -S examples/applications/distributed_messaging -B build/messaging \
  -DCMAKE_BUILD_TYPE=Release -DWorkers_DIR=/path/to/install/lib/cmake/Workers
cmake --build build/messaging
build/messaging/distributed_messaging tests/domain/tls_fixtures
build/messaging/distributed_messaging tests/domain/tls_fixtures --dispatch
build/messaging/distributed_messaging tests/domain/tls_fixtures --reject-peers
build/messaging/distributed_messaging tests/domain/tls_fixtures --policy-replay
build/messaging/distributed_messaging tests/domain/tls_fixtures --queued-revocation
ctest --test-dir build/messaging --output-on-failure
```

| Mode | Verified behavior |
|---|---|
| Default | Mutual TLS, both principals, trust anchor and distinct session IDs |
| `--dispatch` | Three binary frames, exact bytes and one callback each; fresh session IDs on reconnect |
| `--reject-peers` | Positive CRL control; server refuses wrong SAN, untrusted CA and revoked certificate before admission |
| `--policy-replay` | Missing route denial spends sequence; retained source rejects replay and lower sequence; valid traffic still works |
| `--queued-revocation` | Two authenticated enqueues, exact metadata and payload of first delivery; capability revocation denies pending and new records |

All runtime checks remain active in optimized builds. Exit 2 means invalid
CLI; exit 1 means an unexpected runtime failure. The default TLS I/O budgets
are inherited from the library. Queue admission is not a remote delivery ACK;
replay state is local to the authenticated source, not durable global deduplication.
No peer-provided logical identity is trusted. This example does not provision
credentials, deploy multiple machines, or provide a network scheduler.

For the fresh installed-package regression suite, use the repository-root CMake
`audit-examples` target (configure with `cmake --preset qualification` first).
See [qualification status](../../../docs/candidate_status.md).
