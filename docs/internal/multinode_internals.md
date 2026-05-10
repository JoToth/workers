# Multinode internals

Multinode is **optional** at build time. When enabled, built-in connectors are compiled in.

## Factories and nullability

Factories return `std::unique_ptr<Connector>`. When a feature is compiled out, the factory returns `nullptr`.

This keeps:
- a stable symbol surface (no missing symbols)
- simple runtime detection of feature availability

## Windows DLL note

Templates must not be marked `__declspec(dllimport/dllexport)` unless explicitly instantiated.
For that reason, `ConnectorFactory<Options>` is header-only and not exported.

See:
- [Multinode concept](../concepts/multinode.md)
- [Connector API](../api/multinode_connector.md)
- [Factory API](../api/multinode_factories.md)
