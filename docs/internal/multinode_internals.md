# Multinode internals

The transport interface is [`Connector`](../../include/Workers/multinode/connector.hpp).
The implementation selects [`inproc`](../../src/multinode/inproc_connector.cpp),
[`tcp`](../../src/multinode/tcp_connector.cpp) or
[`mqtt`](../../src/multinode/mqtt_connector.cpp) through factory functions;
compiled-out backends use nullable stubs. The in-process link is explicitly
shared by its endpoints. MQTT uses private libmosquitto state; public headers
contain no libmosquitto types. Managed transport variants coordinate network
threads with Workers execution contexts; see [direct API](../api/workers.md).

Transport callbacks do not confer logical authorization. The separate
[`multinode_message_admission.cpp`](../../src/runtime/multinode_message_admission.cpp)
validates host-provided session identity, binding, envelope evidence and
sequence state before logical message admission. Consumed verified sequences
are not replayed merely because application policy denies delivery. The optional
[`tls_authenticated_channel.cpp`](../../src/runtime/tls_authenticated_channel.cpp)
provides authenticated channel evidence; callers must configure trust and peer
mapping. Do not substitute raw connector IDs for authenticated principals.

See [connector concepts](../concepts/multinode.md) and [runtime API](../api/runtime.md).
