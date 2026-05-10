# Registry

Namespace: `Workers::Multinode`

Header: `Workers/multinode/registry.hpp`

## Purpose

`Registry` stores connector factories keyed by scheme and can create connectors by scheme.

## Typical usage

```cpp
Workers::Multinode::Registry reg;
// reg.add(std::make_unique<MyFactory>());
auto c = reg.create("tcp", opts);
```

## Notes

- `register_builtin_connectors(reg)` registers the built-in factories that can be created from options alone.
- `inproc` is intentionally not registered there because it requires an explicit shared link.
- `create()` returns `nullptr` on lookup failure or backend creation failure.
- The registry assumes the caller uses the matching options type for a scheme. Mixing scheme and options types is invalid usage.

See also:
- [Factories](multinode_factories.md)
- [Connector](multinode_connector.md)
