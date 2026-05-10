# Multinode connectors

Multinode support is optional at build time.

- If `WORKERS_ENABLE_MULTINODE=OFF`, connector factories exist but return `nullptr`.
- If enabled, built-in connectors can still be compiled out individually.

## Connector contract

A connector:
- starts with `start(handler)`
- delivers messages to `handler` (typically from an internal IO thread)
- sends messages via `publish(message)`

Thread-safety rules are connector-specific; the default in-proc connector is safe for concurrent publish.

See:
- [Connector API](../api/multinode_connector.md)
- [Registry API](../api/multinode_registry.md)
- [Connector factories](../api/multinode_factories.md)
