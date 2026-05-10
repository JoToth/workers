# Message

Namespace: `Workers::Queue`

Header: `Workers/queue/message.hpp`

## Synopsis

```cpp
struct Message {
  std::string topic;
  std::vector<std::uint8_t> body;
};
```

## Usage

`topic` is a routing key. `body` holds arbitrary bytes.

Messages are used by multinode connectors and examples, but you can also use them in-process.

See also:
- [Connectors](../concepts/multinode.md)
