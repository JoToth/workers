# Connector

Namespace: `Workers::Multinode`

Header: `Workers/multinode/connector.hpp`

## Synopsis

```cpp
class Connector {
public:
  virtual ~Connector() = default;
  virtual void start(MessageHandler on_msg) = 0;
  virtual void stop() = 0;
  virtual void publish(Workers::Queue::Message msg) = 0;
  virtual std::string id() const = 0;
};
using ConnectorPtr = std::unique_ptr<Connector>; // nullable
```

## Contract

- `start(handler)` begins receiving messages.
- `stop()` stops background activity and unblocks waits.
- `publish(msg)` sends a message.

## Nullability

Factories may return `nullptr` if a connector is not compiled in or cannot be created.

See:
- [Factories](multinode_factories.md)
- [Multinode concepts](../concepts/multinode.md)

## Related internal notes

- [Multinode internals](../internal/multinode_internals.md)
