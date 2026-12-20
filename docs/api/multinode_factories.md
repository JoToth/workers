# Connector factories

Header: `Workers/multinode/connectors.hpp`

Workers provides linkable factory functions for the connector backends that are compiled in.

## Available factories

- `make_inproc_link()`
- `make_inproc(link, options)`
- `make_tcp(options)`
- `make_mqtt(options)`

## Important semantics

### In-process connectors

`inproc` requires an explicit shared link. Callers create a link with `make_inproc_link()` and then bind endpoints to that link. This keeps topology explicit and avoids creating half-connected in-process connectors implicitly.

### Failure cases

Factory functions return `nullptr` when the relevant backend is unavailable. Common reasons are:

- multinode support is compiled out
- the specific backend is compiled out
- options are rejected by the backend implementation

### MQTT

The MQTT 3.1.1 implementation is optional (`WORKERS_ENABLE_MQTT=ON`,
libmosquitto >= 2.0); the default OFF build retains all nullable factory
symbols. See [Managed MQTT](workers.md#managed-mqtt-network-thread) for the
managed-thread, authentication, TLS and delivery contract. The U18 real-broker and kernel runtime tests passed; the MQTT-enabled installed distribution evidence remains separate. The backend is private and can be
replaced without exposing libmosquitto in public headers.

See also:
- [Connector](multinode_connector.md)
- [Registry](multinode_registry.md)
- [Multinode concepts](../concepts/multinode.md)
