# Changelog

## 1.0.0

- C++20 local worker/task facade, typed thread and pool supervision, cancellation,
  deadlines, scheduling and CPU affinity.
- Optional Linux process runtime and explicit policy-backed executable isolation:
  namespaces, seccomp, cgroup v2 limits, controlled inherited IPC endpoints,
  multithreaded-host executable launch, lifecycle and restart supervision.
- In-process, TCP and optional libmosquitto MQTT transports; optional authenticated TLS.
- Managed cgroup domains, threaded leaves and cpuset profiles with documented
  authority and ownership prerequisites.
- Installed CMake targets, application examples, Doxygen documentation and
  independent runtime, sanitizer, stress, ABI and operational checks.
- Initial Linux shared-library ABI epoch 1. Consumers of pre-release or 0.4.0
  binaries must rebuild. No cross-version binary compatibility guarantee.

See [API and ownership](docs/public/stability.md), [migration](docs/migration_0_4_to_1_0.md)
and [verification status](docs/candidate_status.md). Independent external
policy-owner deployment is outside the qualified support scope.
