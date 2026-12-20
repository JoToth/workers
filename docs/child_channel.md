# Legacy request/reply compatibility

There is no installed `ChildChannel` or `ChildService` component. Ordinary process execution starts a program without READY, a dedicated socket, or a request/reply callback.

The old framed IPC protocol is retained as an explicit compatibility path for existing lifecycle and message-admission contracts. Set `ProcessSpec::legacy_request_reply = true` explicitly when exercising it. The checkout-only `tests/support/legacy_request_reply_peer.hpp` is a test/example peer, not an installed API or proposed messaging abstraction. Application messaging is transport-independent and separate from execution. The compatibility protocol is retained in 1.0.0; its U18 runtime regression passed. The checkout-only peer is not a public child API. Any future replacement is separate release work.
