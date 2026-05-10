# Public vs Internal APIs

Workers has two "flavours" of APIs:

## Public API (stable)

Everything under `include/Workers/**` is considered **public API** unless explicitly marked *internal* in the header.

Public APIs aim to be:
- source compatible across minor releases
- documented and tested
- suitable for third-party use (your application/library)

See:
- [API index](../api/namespace_workers.md)
- [Getting started](../getting_started.md)

## Internal API (unstable)

Internal APIs are **implementation details**. They may change at any time.

Internal APIs include:
- `src/**`
- test utilities under `tests/**`
- any symbol or file documented as `@ingroup WorkersInternal`

Internal documentation exists to make maintenance and extension easier, but it is not a compatibility promise.

See:
- [Internal overview](../internal/overview.md)

## How to extend Workers safely

If you want to extend Workers, prefer these extension points:

- **Multinode connectors**: implement `Workers::Multinode::Connector`
- **Connector factories**: implement `Workers::Multinode::ConnectorFactory<Options>`
- **Scheduling policies**: use `try_get_worker(id)` + `submit_to(handle, ...)` for sticky locality

See:
- [Multinode connector API](../api/multinode_connector.md)
- [Multinode concept](../concepts/multinode.md)

## Release posture

The current release should be treated as **experimental**. The thread-pool and blocking-queue APIs are the most mature parts of the project. Multinode transport APIs are usable, but some backends are intentionally optional or stubbed.
