#include <Workers/runtime/tls_authenticated_channel.hpp>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>
#include <future>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <array>
#include <utility>
#include <memory>
#include <vector>
namespace {
using namespace Workers::runtime;
struct Fd {
    explicit Fd(int fd) : value(fd) { if (fd < 0) throw std::runtime_error("socket operation failed"); }
    ~Fd() { ::close(value); }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    const int value;
};
void check(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
struct TcpPair {
    Fd listener{::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0)};
    Fd client{::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0)};
    Fd server{connect_pair()};
    int connect_pair() {
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        check(::bind(listener.value, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0, "bind failed");
        check(::listen(listener.value, 1) == 0, "listen failed");
        socklen_t len = sizeof(address);
        check(::getsockname(listener.value, reinterpret_cast<sockaddr*>(&address), &len) == 0, "getsockname failed");
        check(::connect(client.value, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0, "connect failed");
        return ::accept4(listener.value, nullptr, nullptr, SOCK_CLOEXEC);
    }
};
TlsChannelOptions options(const std::string& dir, bool server) {
    const std::string local = server ? "server" : "client";
    return {dir + "/workers-test-root.pem", dir + "/" + local + ".pem",
            dir + "/" + local + ".key.pem", server ? "client.example.test" : "server.example.test", {}};
}
using Workers::Queue::Message;

// Keep the socket aliases alive, but perform I/O only through the channels.
struct Channels {
    TcpPair sockets;
    std::unique_ptr<TlsAuthenticatedChannel> client, server;
    Channels(const TlsChannelOptions& client_options, const TlsChannelOptions& server_options) {
        auto incoming = std::async(std::launch::async, [&] {
            return TlsAuthenticatedChannel::authenticate(sockets.server.value, TlsChannelRole::server, server_options);
        });
        client = TlsAuthenticatedChannel::authenticate(sockets.client.value, TlsChannelRole::client, client_options);
        server = incoming.get();
    }
    explicit Channels(const std::string& dir) : Channels(options(dir, false), options(dir, true)) {}
    void verify() const {
        check(client && server, "mutual TLS authentication failed");
        const auto& c = client->identity();
        const auto& s = server->identity();
        check(c.peer == "server.example.test" && s.peer == "client.example.test", "unexpected peer identity");
        check(!c.trust_root.empty() && c.trust_root == s.trust_root, "trust anchor mismatch");
        check(!c.session.empty() && !s.session.empty() && c.session != s.session, "invalid session identity");
    }
};
int baseline(const std::string& dir) {
    Channels channels(dir);
    channels.verify();
    std::cout << "mutual_tls=1 peers_verified=2 distinct_sessions=1\n";
    return 0;
}
struct LogicalPeer {
    DomainTree tree;
    const DomainHandle sender = tree.create_child(tree.root()).value();
    const WorkerHandle worker = tree.attach_worker(sender).value();
    const DomainHandle target = tree.create_child(tree.root()).value();
    static constexpr std::uint32_t code = 42;
    const MessageIdentity identity{sender, worker};
    const std::vector<MessageRoute> routes{{sender, target}};
};
// Only the explicitly configured authenticated peer maps to this logical worker.
std::unique_ptr<TlsAuthenticatedChannel> bind_peer(Channels& channels, const LogicalPeer& peer) {
    channels.verify();
    check(channels.server->identity().peer == "client.example.test" &&
          peer.tree.owns_worker(peer.sender, peer.worker), "peer mapping failed");
    return std::move(channels.server);
}
struct Routed {
    LogicalPeer peer;
    Channels channels;
    TlsSessionSource source;
    MultinodeMessageAdmission adapter;
    explicit Routed(const std::string& dir)
        : channels(dir), source(bind_peer(channels, peer), peer.identity, peer.code, peer.target),
          adapter(peer.tree, source, source.identity(), peer.identity, peer.routes) {}
    void send(std::uint64_t seq, const Message& msg) {
        check(channels.client->send(seq, peer.code, msg), "TLS send failed");
    }
    void live() const {
        check(!source.failed() && !channels.client->failed(), "unexpected terminal TLS failure");
    }
};
void verify_message(const Message& actual, const Message& expected) {
    check(actual.topic == expected.topic && actual.body == expected.body, "binary message mismatch");
}
const std::array<Message, 3> messages{{
    {std::string("a\0b", 3), {0, 255, 7}},
    {"second", {255, 0, 1, 128}},
    {"third", {9, 0, 255, 42, 0}}
}};
int dispatch(const std::string& dir) {
    Routed r(dir);
    unsigned sent = 0, delivered = 0, verified = 0;
    for (const auto& msg : messages) {
        r.send(sent + 1, msg);
        ++sent;
        const auto before = delivered;
        check(r.adapter.try_dispatch(r.peer.target, [&](const Message& actual) {
            ++delivered;
            verify_message(actual, msg);
            ++verified;
        }), "authenticated dispatch failed");
        check(delivered == before + 1, "unexpected delivery count");
    }
    r.live();
    Channels fresh(dir);
    fresh.verify();
    check(fresh.client->identity().session != r.channels.client->identity().session &&
          fresh.server->identity().session != r.source.identity().session, "reused session identity");
    check(sent == messages.size() && delivered == sent && verified == sent, "incomplete dispatch");
    std::cout << "messages_sent=" << sent << " messages_delivered=" << delivered
              << " binary_verified=" << verified << " peer_bound=1 reconnect_distinct=1\n";
    return 0;
}
int reject_peers(const std::string& dir) {
    // Use the same CRL-enforcing server for the valid control and the revoked peer.
    auto with_crl = options(dir, true);
    with_crl.crl_pem = dir + "/root.crl.pem";
    { Channels valid(options(dir, false), with_crl); valid.verify(); }
    auto wrong_san = options(dir, true);
    wrong_san.expected_peer = "wrong.example.test";
    auto other_ca = options(dir, false);
    other_ca.certificate_chain_pem = dir + "/other-client.pem";
    other_ca.private_key_pem = dir + "/other-client.key.pem";
    auto revoked = options(dir, false);
    revoked.certificate_chain_pem = dir + "/revoked-client.pem";
    revoked.private_key_pem = dir + "/revoked-client.key.pem";
    unsigned callbacks = 0;
    const auto denied = [&](const TlsChannelOptions& c, const TlsChannelOptions& s) {
        Channels attempt(c, s);
        // Admission is unreachable without a server-authenticated channel.
        // Fail immediately on unexpected acceptance; do not deliver anything.
        check(!attempt.server, "unauthorized peer authenticated");
        return true;
    };
    const bool san_denied = denied(options(dir, false), wrong_san);
    const bool ca_denied = denied(other_ca, options(dir, true));
    const bool revoked_denied = denied(revoked, with_crl);
    std::cout << "valid_control=1 wrong_san_denied=" << san_denied
              << " untrusted_ca_denied=" << ca_denied << " revoked_peer_denied=" << revoked_denied
              << " callbacks=" << callbacks << '\n';
    return 0;
}
int policy_replay(const std::string& dir) {
    Routed r(dir);
    MultinodeMessageAdmission no_route(r.peer.tree, r.source, r.source.identity(), r.peer.identity);
    unsigned callbacks = 0, delivered = 0;
    const auto attempt = [&](MultinodeMessageAdmission& adapter, std::uint64_t seq,
                             const Message& msg, bool expected) {
        r.send(seq, msg);
        const auto before = callbacks;
        const bool ok = adapter.try_dispatch(r.peer.target, [&](const Message& actual) {
            ++callbacks;
            verify_message(actual, msg);
        });
        check(ok == expected && callbacks == before + (expected ? 1u : 0u), "policy/replay result mismatch");
        if (ok) ++delivered;
        r.live();
        return !ok;
    };
    const bool route_denied = attempt(no_route, 1, messages[0], false);
    MultinodeMessageAdmission rebound(r.peer.tree, r.source, r.source.identity(), r.peer.identity, r.peer.routes);
    const bool spent = attempt(rebound, 1, messages[0], false);
    attempt(rebound, 3, messages[1], true);
    const bool replay = attempt(rebound, 3, messages[1], false);
    const bool out_of_order = attempt(rebound, 2, messages[2], false);
    attempt(rebound, 4, messages[2], true);
    check(delivered == 2 && callbacks == 2, "unexpected policy delivery count");
    std::cout << "route_denied=" << route_denied << " denied_sequence_spent=" << spent
              << " replay_denied=" << replay << " out_of_order_denied=" << out_of_order
              << " delivered=" << delivered << " callbacks=" << callbacks << " channel_live=1\n";
    return 0;
}
int queued_revocation(const std::string& dir) {
    Routed r(dir);
    MessageAdmissionQueue queue(r.peer.tree, r.peer.routes);
    unsigned enqueued = 0, delivered = 0, callbacks = 0, metadata_verified = 0;
    for (unsigned i = 0; i < 2; ++i) {
        r.send(i + 1, messages[i]);
        check(r.adapter.try_enqueue(r.peer.target, queue), "authenticated enqueue failed");
        ++enqueued;
    }
    auto first = queue.try_dispatch([&](const QueuedMessageMetadata& meta, const Message& msg) {
        ++callbacks;
        check(meta.sender.domain == r.peer.sender && meta.sender.worker == r.peer.worker &&
              meta.target == r.peer.target && !meta.broker, "queued identity mismatch");
        verify_message(msg, messages[0]);
        ++metadata_verified;
    });
    check(first == QueueDispatchResult::delivered && callbacks == 1, "initial queue delivery failed");
    ++delivered;
    check(r.peer.tree.revoke_capability(r.peer.sender, Capability::message_send), "revocation failed");
    const auto unexpected = [&](const QueuedMessageMetadata&, const Message&) { ++callbacks; };
    const bool pending_denied = queue.try_dispatch(unexpected) == QueueDispatchResult::rejected;
    check(pending_denied && callbacks == 1, "revoked pending item delivered");
    r.send(3, messages[2]);
    const bool new_denied = !r.adapter.try_enqueue(r.peer.target, queue);
    check(new_denied, "revoked new item enqueued");
    const bool empty = queue.try_dispatch(unexpected) == QueueDispatchResult::empty;
    check(empty && callbacks == 1, "queue not empty after rejection");
    r.live();
    std::cout << "enqueued=" << enqueued << " delivered=" << delivered
              << " metadata_verified=" << metadata_verified << " revoked_pending_denied=" << pending_denied
              << " new_message_denied=" << new_denied << " queue_empty=" << empty
              << " callbacks=" << callbacks << '\n';
    return 0;
}
int usage() {
    std::cerr << "Usage: distributed_messaging <test-credential-directory> [--dispatch | --reject-peers | --policy-replay | --queued-revocation]\n";
    return 2;
}
}
int main(int argc, char** argv) {
    if (argc < 2 || argc > 3 || std::string_view(argv[1]).empty() || std::string_view(argv[1]).starts_with("--")) return usage();
    try {
        const std::string dir = argv[1];
        if (argc == 2) return baseline(dir);
        const std::string_view mode = argv[2];
        if (mode == "--dispatch") return dispatch(dir);
        if (mode == "--reject-peers") return reject_peers(dir);
        if (mode == "--policy-replay") return policy_replay(dir);
        if (mode == "--queued-revocation") return queued_revocation(dir);
        return usage();
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
