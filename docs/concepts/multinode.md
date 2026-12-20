# Multinode connectors

Multinode support is optional. With `WORKERS_ENABLE_MULTINODE=OFF` the
factories remain linkable but return null. TCP and MQTT can also be disabled
independently when multinode is enabled. Inproc requires an explicit shared link.

A connector starts with `start(handler)`, invokes the callback for incoming
messages, publishes via `publish(message)`, and stops with `stop()`. A publish
call is not a remote delivery acknowledgement. Lifecycle and callback contracts
are backend-specific; see [Connector API](../api/multinode_connector.md),
[factory API](../api/multinode_factories.md), and [managed transports](../api/workers.md).

## Authentication boundary

Connector IDs, message topics and payloads do not authenticate a peer.
`runtime::MultinodeSessionSource` is a trusted host interface for authenticated
session/evidence metadata. `runtime::MultinodeMessageAdmission` validates the
session binding and verified envelope, consumes replay sequence state and
applies the logical admission policy. The optional Linux/OpenSSL
`TlsAuthenticatedChannel` and `TlsSessionSource` implement the separate
certificate-authenticated channel and evidence source. Raw TCP, MQTT and inproc
connectors do not automatically provide that admission contract. See
[runtime integration](../api/runtime.md) and [multinode internals](../internal/multinode_internals.md).
