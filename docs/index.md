# Workers Documentation

Workers is a C++20 worker, queue and messaging library with optional Linux
process-backed workers, isolation and authenticated TLS. It is not a daemon.

## Start here

- [Verification status and support boundaries](candidate_status.md)
- [Getting started](getting_started.md)
- [Build configurations and installed targets](configuration.md)
- [Direct Workers API](api/workers.md)
- [Public API reference](api/namespace_workers.md)
- [Application examples](application_examples.md)
- [Process API and lifecycle](api/process.md)
- [Runtime integration API](api/runtime.md)
- [Historical request/reply](child_channel.md)
- [Policy-backed process worker](process_policy.md)
- [Restart and supervision](api/restart.md)
- [Operations and supported isolation profiles](operations.md)

## Developer reference

- [Architecture](architecture.md), [thread model](concepts/thread_model.md),
  [queue model](concepts/queue_model.md), [multinode](concepts/multinode.md)
- [Internal architecture](internal/overview.md) (contributor implementation notes)
- [Public API stability and ownership](public/stability.md)
- [Host prerequisites](host_setup.md)
- [Testing](testing.md), [coverage](coverage.md), [performance](performance.md)
- [Acceptance criteria and evidence](acceptance.md)
- [Doxygen and documentation maintenance](documentation.md)
- [Contributing](../CONTRIBUTING.md), [glossary](glossary/glossary.md),
  [sticky scheduling](recipes/sticky_by_topic.md)

## Optional integration

- [Process runtime contracts](process_runtime.md)
- [Linux deployment and systemd](deployment.md)
- [Normal installed Secure Worker startup](normal_secure_worker_usage.md)
- [Operational acceptance](operational_acceptance.md)
