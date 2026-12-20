# Registry

Namespace: `Workers::Multinode`

Headers: `Workers/multinode/registry.hpp`, `Workers/multinode/options.hpp`.

## Purpose

`Registry` stores connector factories keyed by scheme and can create connectors by scheme.

## Typical usage

```cpp
Workers::Multinode::Registry reg;
Workers::Multinode::register_builtin_connectors(reg);
Workers::Multinode::TcpOptions opts;
opts.id = "example";
opts.connect_host = "127.0.0.1";
opts.connect_port = 9000;
if (reg.has("tcp")) {
    auto c = reg.create("tcp", opts); // check for null; configure opts first
}
```

## Notes

- `register_builtin_connectors(reg)` registers the built-in factories that can be created from options alone.
- `inproc` is intentionally not registered there because it requires an explicit shared link.
- `create()` returns `nullptr` on lookup failure or backend creation failure.
- Configure the registry before concurrent use; do not mutate it during lookups. The registry assumes the caller uses the matching options type for a scheme. Mixing scheme and options types is invalid usage.

See also:
- [Factories](multinode_factories.md)
- [Connector](multinode_connector.md)
