#include <catch2/catch_test_macros.hpp>
#include <Workers/runtime/tls_authenticated_channel.hpp>

#include <openssl/ssl.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <signal.h>
#include <unistd.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <sys/wait.h>
#include <cerrno>
#include <filesystem>
#include <sys/stat.h>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <chrono>
#include <array>
#ifdef ECHO_CHILD_PATH
#include <Workers/runtime/process_message_admission.hpp>
#endif

namespace {
using namespace Workers::runtime;
struct Fd {
  int value = -1;
  explicit Fd(int fd) : value(fd) { REQUIRE(fd >= 0); }
  ~Fd() { if (value >= 0) ::close(value); }
  Fd(const Fd&) = delete;
  Fd& operator=(const Fd&) = delete;
};
void bounded_socket(int fd) {
  const timeval timeout{2, 0};
  REQUIRE(::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) == 0);
  REQUIRE(::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) == 0);
}
struct TcpPair {
  Fd listener{::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0)};
  Fd client{::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0)};
  Fd server;
  explicit TcpPair(bool small_buffers = false) : server(connect_pair(small_buffers)) {}
 private:
  int connect_pair(bool small_buffers) {
    if (small_buffers) {
      const int size = 4096;
      REQUIRE(::setsockopt(listener.value, SOL_SOCKET, SO_RCVBUF, &size, sizeof(size)) == 0);
      REQUIRE(::setsockopt(client.value, SOL_SOCKET, SO_SNDBUF, &size, sizeof(size)) == 0);
    }
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    REQUIRE(::bind(listener.value, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0);
    REQUIRE(::listen(listener.value, 1) == 0);
    socklen_t len = sizeof(address);
    REQUIRE(::getsockname(listener.value, reinterpret_cast<sockaddr*>(&address), &len) == 0);
    bounded_socket(client.value);
    REQUIRE(::connect(client.value, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0);
    const int fd = ::accept4(listener.value, nullptr, nullptr, SOCK_CLOEXEC);
    if (fd >= 0) {
      try { bounded_socket(fd); }
      catch (...) { ::close(fd); throw; }
    }
    return fd;
  }
};
std::string pem(const std::string& name) { return std::string(WORKERS_TLS_FIXTURE_DIR) + "/" + name + ".pem"; }
TlsChannelOptions client_options(const std::string& certificate = "client") {
  return {pem("workers-test-root"), pem(certificate), pem(certificate + ".key"), "server.example.test", {}};
}
TlsChannelOptions server_options() {
  return {pem("workers-test-root"), pem("server"), pem("server.key"), "client.example.test", {}};
}
struct Result {
  std::optional<MultinodeSessionIdentity> client;
  std::optional<MultinodeSessionIdentity> server;
};
Result exchange(TlsChannelOptions client, TlsChannelOptions server) {
  TcpPair sockets;
  auto incoming = std::async(std::launch::async, [&] {
    return TlsAuthenticatedChannel::authenticate(sockets.server.value, TlsChannelRole::server, server);
  });
  auto outgoing = TlsAuthenticatedChannel::authenticate(sockets.client.value, TlsChannelRole::client, client);
  auto accepted = incoming.get();
  Result result;
  if (outgoing) result.client = outgoing->identity();
  if (accepted) result.server = accepted->identity();
  return result;
}
// Independent OpenSSL peer, not the production channel API. Used to exercise
// a missing client certificate and TLS 1.2 without altering host config.
bool server_accepts_external(bool client_certificate, int version) {
  TcpPair sockets;
  auto opts = server_options();
  using Ctx = std::unique_ptr<SSL_CTX, decltype(&SSL_CTX_free)>;
  using Ssl = std::unique_ptr<SSL, decltype(&SSL_free)>;
  Ctx ctx(SSL_CTX_new(TLS_client_method()), SSL_CTX_free);
  REQUIRE(ctx);
  REQUIRE(SSL_CTX_set_min_proto_version(ctx.get(), version) == 1);
  REQUIRE(SSL_CTX_set_max_proto_version(ctx.get(), version) == 1);
  REQUIRE(SSL_CTX_load_verify_locations(ctx.get(), pem("workers-test-root").c_str(), nullptr) == 1);
  SSL_CTX_set_verify(ctx.get(), SSL_VERIFY_PEER, nullptr);
  if (client_certificate) {
    REQUIRE(SSL_CTX_use_certificate_chain_file(ctx.get(), pem("client").c_str()) == 1);
    REQUIRE(SSL_CTX_use_PrivateKey_file(ctx.get(), pem("client.key").c_str(), SSL_FILETYPE_PEM) == 1);
  }
  Ssl ssl(SSL_new(ctx.get()), SSL_free);
  REQUIRE(ssl);
  REQUIRE(SSL_set_fd(ssl.get(), sockets.client.value) == 1);
  auto incoming = std::async(std::launch::async, [&] {
    return TlsAuthenticatedChannel::authenticate(sockets.server.value, TlsChannelRole::server, opts);
  });
  (void)SSL_connect(ssl.get());
  return static_cast<bool>(incoming.get());
}
} // namespace

TEST_CASE("TLS channel authenticates both peers and derives the configured anchor fingerprint", "[messaging][tls]") {
  const auto r = exchange(client_options(), server_options());
  REQUIRE(r.client.has_value());
  REQUIRE(r.server.has_value());
  const std::string root = "e350b4183c2acb6bdaba15e88609eaca2eaace45f98ea4aaaf3e0354cdd48494";
  REQUIRE(r.client->trust_root == root);
  REQUIRE(r.server->trust_root == root);
  REQUIRE(r.client->peer == "server.example.test");
  REQUIRE(r.server->peer == "client.example.test");
  REQUIRE(r.client->session.size() == 64);
  REQUIRE(r.server->session.size() == 64);
  REQUIRE(r.client->session != r.server->session);
}
TEST_CASE("TLS channel reconnect creates a new local incarnation", "[messaging][tls]") {
  const auto first = exchange(client_options(), server_options());
  const auto second = exchange(client_options(), server_options());
  REQUIRE((first.client && first.server && second.client && second.server));
  REQUIRE(first.client->session != second.client->session);
  REQUIRE(first.server->session != second.server->session);
}
TEST_CASE("TLS client refuses a valid certificate for a different configured peer", "[messaging][tls]") {
  auto client = client_options();
  client.expected_peer = "other.example.test";
  REQUIRE_FALSE(exchange(client, server_options()).client.has_value());
}
TEST_CASE("TLS server refuses a valid certificate for a different configured peer", "[messaging][tls]") {
  auto server = server_options();
  server.expected_peer = "other.example.test";
  REQUIRE_FALSE(exchange(client_options(), server).server.has_value());
}
TEST_CASE("TLS peer name must match the configured SAN exactly including case", "[messaging][tls]") {
  auto server = server_options();
  server.expected_peer = "CLIENT.example.test";
  REQUIRE_FALSE(exchange(client_options(), server).server.has_value());
}
TEST_CASE("TLS peer wildcard SAN is not an exact authorized principal", "[messaging][tls]") {
  REQUIRE_FALSE(exchange(client_options("wildcard-client"), server_options()).server.has_value());
  auto server = server_options();
  server.expected_peer = "*.example.test";
  REQUIRE_FALSE(exchange(client_options("wildcard-client"), server).server.has_value());
}
TEST_CASE("TLS peer common name is not a DNS SAN identity", "[messaging][tls]") {
  REQUIRE_FALSE(exchange(client_options("cn-client"), server_options()).server.has_value());
}
TEST_CASE("TLS server refuses a client issued by an untrusted anchor", "[messaging][tls]") {
  REQUIRE_FALSE(exchange(client_options("other-client"), server_options()).server.has_value());
}
TEST_CASE("TLS client refuses a server issued by an untrusted anchor", "[messaging][tls]") {
  auto client = client_options();
  client.trust_anchor_pem = pem("workers-test-other-root");
  REQUIRE_FALSE(exchange(client, server_options()).client.has_value());
}
TEST_CASE("TLS server refuses expired peer certificates", "[messaging][tls]") {
  REQUIRE_FALSE(exchange(client_options("expired-client"), server_options()).server.has_value());
}
TEST_CASE("TLS server requires a client certificate and rejects TLS 1.2", "[messaging][tls]") {
  REQUIRE_FALSE(server_accepts_external(false, TLS1_3_VERSION));
  REQUIRE_FALSE(server_accepts_external(true, TLS1_2_VERSION));
}
TEST_CASE("TLS configured CRL accepts valid peers and refuses a revoked peer", "[messaging][tls]") {
  auto server = server_options();
  server.crl_pem = pem("root.crl");
  const auto valid = exchange(client_options(), server);
  REQUIRE((valid.client && valid.server));
  REQUIRE_FALSE(exchange(client_options("revoked-client"), server).server.has_value());
}
TEST_CASE("TLS invalid host configuration fails closed before handshake", "[messaging][tls]") {
  TcpPair sockets;
  const auto refuses = [&](const TlsChannelOptions& opts) {
    REQUIRE_FALSE(TlsAuthenticatedChannel::authenticate(sockets.server.value, TlsChannelRole::server, opts));
  };
  auto opts = server_options();
  opts.expected_peer.clear();
  refuses(opts);
  opts = server_options();
  opts.trust_anchor_pem = pem("missing");
  refuses(opts);
  opts = server_options();
  opts.private_key_pem = pem("client.key");
  refuses(opts);
  opts = server_options();
  opts.crl_pem = pem("missing");
  refuses(opts);
  opts = server_options();
  opts.private_key_pem = pem("server.encrypted.key");
  refuses(opts);
  opts = server_options();
  opts.trust_anchor_pem = pem("client"); // leaf is not a CA
  refuses(opts);
  opts = server_options();
  opts.crl_pem = pem("client"); // certificate is not a CRL
  refuses(opts);
  REQUIRE_FALSE(TlsAuthenticatedChannel::authenticate(sockets.server.value, static_cast<TlsChannelRole>(99), server_options()));
  REQUIRE_FALSE(TlsAuthenticatedChannel::authenticate(-1, TlsChannelRole::server, server_options()));
}

namespace {
using Workers::Queue::Message;
struct LogicalPeer {
  DomainTree tree;
  DomainHandle sender = tree.create_child(tree.root()).value();
  WorkerHandle worker = tree.attach_worker(sender).value();
  DomainHandle target = tree.create_child(tree.root()).value();
  static constexpr std::uint32_t code = 0x12345678;
};
struct ChannelPair {
  TcpPair sockets;
  std::unique_ptr<TlsAuthenticatedChannel> client, server;
  explicit ChannelPair(TlsChannelOptions client_opts = client_options(),
                       TlsChannelOptions server_opts = server_options(), bool small_buffers = false)
      : sockets(small_buffers) {
    auto accepted = std::async(std::launch::async, [&] {
      return TlsAuthenticatedChannel::authenticate(sockets.server.value, TlsChannelRole::server, server_opts);
    });
    client = TlsAuthenticatedChannel::authenticate(sockets.client.value, TlsChannelRole::client, client_opts);
    server = accepted.get();
    REQUIRE(client);
    REQUIRE(server);
  }
};
// Independent wire encoder and TLS peer, so malformed input cannot be masked
// by the production sender's local validation.
using RawCtx = std::unique_ptr<SSL_CTX, decltype(&SSL_CTX_free)>;
using RawSsl = std::unique_ptr<SSL, decltype(&SSL_free)>;
struct RawPair {
  TcpPair sockets;
  RawCtx context{SSL_CTX_new(TLS_client_method()), SSL_CTX_free};
  RawSsl client{nullptr, SSL_free};
  std::unique_ptr<TlsAuthenticatedChannel> server;
  explicit RawPair(TlsChannelOptions server_opts = server_options()) {
    REQUIRE(context);
    REQUIRE(SSL_CTX_set_min_proto_version(context.get(), TLS1_3_VERSION) == 1);
    REQUIRE(SSL_CTX_set_max_proto_version(context.get(), TLS1_3_VERSION) == 1);
    REQUIRE(SSL_CTX_load_verify_locations(context.get(), pem("workers-test-root").c_str(), nullptr) == 1);
    SSL_CTX_set_verify(context.get(), SSL_VERIFY_PEER, nullptr);
    REQUIRE(SSL_CTX_use_certificate_chain_file(context.get(), pem("client").c_str()) == 1);
    REQUIRE(SSL_CTX_use_PrivateKey_file(context.get(), pem("client.key").c_str(), SSL_FILETYPE_PEM) == 1);
    client.reset(SSL_new(context.get()));
    REQUIRE(client);
    REQUIRE(SSL_set_fd(client.get(), sockets.client.value) == 1);
    auto accepted = std::async(std::launch::async, [&] {
      return TlsAuthenticatedChannel::authenticate(sockets.server.value, TlsChannelRole::server, server_opts);
    });
    const int connected = SSL_connect(client.get());
    server = accepted.get();
    REQUIRE(connected == 1);
    REQUIRE(server);
  }
  void write(const std::vector<std::uint8_t>& bytes) {
    std::size_t written = 0;
    REQUIRE(SSL_write_ex(client.get(), bytes.data(), bytes.size(), &written) == 1);
    REQUIRE(written == bytes.size());
  }
};
std::vector<std::uint8_t> wire_header(std::uint32_t version = 1, std::uint64_t sequence = 1,
    std::uint32_t target = LogicalPeer::code, std::uint32_t topic = 0, std::uint32_t body = 0) {
  std::vector<std::uint8_t> result;
  const auto append = [&](std::uint64_t value, unsigned count) {
    for (unsigned i = count; i > 0; --i) result.push_back(static_cast<std::uint8_t>(value >> ((i-1)*8)));
  };
  append(version, 4); append(sequence, 8); append(target, 4); append(topic, 4); append(body, 4);
  return result;
}
void require_terminal(TlsSessionSource& source) {
  REQUIRE_FALSE(source.receive().has_value());
  REQUIRE(source.failed());
  REQUIRE_FALSE(source.receive().has_value());
}
}
TEST_CASE("TLS framing preserves host identity and binary messages over actual TCP", "[messaging][tls][frame]") {
  LogicalPeer f;
  ChannelPair pair;
  const auto identity = pair.server->identity();
  TlsSessionSource source(std::move(pair.server), {f.sender, f.worker}, f.code, f.target);
  const Message message{std::string("a\0b", 3), {0, 255, 7}};
  REQUIRE(pair.client->send(0x123456789abcdef0ULL, f.code, message));
  const auto record = source.receive();
  REQUIRE(record.has_value());
  REQUIRE(record->authenticated_session == identity);
  REQUIRE(record->envelope.has_value());
  REQUIRE(record->verified_envelope.has_value());
  REQUIRE(record->envelope->version == 1);
  REQUIRE(record->envelope->sequence == 0x123456789abcdef0ULL);
  REQUIRE(record->envelope->sender.domain == f.sender);
  REQUIRE(record->envelope->sender.worker == f.worker);
  REQUIRE(record->envelope->target == f.target);
  REQUIRE(record->message.topic == message.topic);
  REQUIRE(record->message.body == message.body);
  REQUIRE(record->verified_envelope->session == identity);
  REQUIRE(record->verified_envelope->header.sequence == record->envelope->sequence);
  REQUIRE(record->verified_envelope->message.topic == message.topic);
  REQUIRE(record->verified_envelope->message.body == message.body);
  REQUIRE_FALSE(source.failed());
}
TEST_CASE("TLS framing handles empty and maximum frames consecutively", "[messaging][tls][frame]") {
  LogicalPeer f;
  ChannelPair pair;
  TlsSessionSource source(std::move(pair.server), {f.sender, f.worker}, f.code, f.target);
  REQUIRE(pair.client->send(1, f.code, {}));
  const Message largest{"x", std::vector<std::uint8_t>(128*1024-1, 0xab)};
  auto written = std::async(std::launch::async, [&] { return pair.client->send(2, f.code, largest); });
  const auto empty = source.receive();
  const auto full = source.receive();
  REQUIRE(written.get());
  REQUIRE(empty.has_value());
  REQUIRE(empty->message.topic.empty());
  REQUIRE(empty->message.body.empty());
  REQUIRE(full.has_value());
  REQUIRE(full->message.topic == largest.topic);
  REQUIRE(full->message.body == largest.body);
}
TEST_CASE("TLS framing rejects oversized local sends without corrupting stream", "[messaging][tls][frame]") {
  LogicalPeer f;
  ChannelPair pair;
  TlsSessionSource source(std::move(pair.server), {f.sender, f.worker}, f.code, f.target);
  REQUIRE_FALSE(pair.client->send(0, f.code, {}));
  REQUIRE_FALSE(pair.client->send(1, f.code, {std::string(128*1024+1, 'x'), {}}));
  REQUIRE_FALSE(pair.client->send(1, f.code, {"x", std::vector<std::uint8_t>(128*1024)}));
  REQUIRE(pair.client->send(1, f.code, {"valid", {1}}));
  const auto record = source.receive();
  REQUIRE(record.has_value());
  REQUIRE(record->message.topic == "valid");
}
TEST_CASE("TLS source refuses unknown wire version before returning evidence", "[messaging][tls][frame]") {
  LogicalPeer f; RawPair pair;
  TlsSessionSource source(std::move(pair.server), {f.sender, f.worker}, f.code, f.target);
  pair.write(wire_header(2));
  require_terminal(source);
}
TEST_CASE("TLS source refuses zero wire sequence before returning evidence", "[messaging][tls][frame]") {
  LogicalPeer f; RawPair pair;
  TlsSessionSource source(std::move(pair.server), {f.sender, f.worker}, f.code, f.target);
  pair.write(wire_header(1, 0));
  require_terminal(source);
}
TEST_CASE("TLS source never redirects an unknown wire route to its bound target", "[messaging][tls][frame]") {
  LogicalPeer f; RawPair pair;
  TlsSessionSource source(std::move(pair.server), {f.sender, f.worker}, f.code, f.target);
  pair.write(wire_header(1, 1, f.code+1));
  require_terminal(source);
}
TEST_CASE("TLS source oversize topic is terminal without reading declared body", "[messaging][tls][frame]") {
  LogicalPeer f; RawPair pair;
  TlsSessionSource source(std::move(pair.server), {f.sender, f.worker}, f.code, f.target);
  pair.write(wire_header(1, 1, f.code, 0xffffffffU));
  pair.write(wire_header());
  require_terminal(source);
}
TEST_CASE("TLS source combined oversize lengths are terminal without resync", "[messaging][tls][frame]") {
  LogicalPeer f; RawPair pair;
  TlsSessionSource source(std::move(pair.server), {f.sender, f.worker}, f.code, f.target);
  pair.write(wire_header(1, 1, f.code, 1, 128*1024));
  pair.write(wire_header());
  require_terminal(source);
}
TEST_CASE("TLS source handles header split across authenticated records", "[messaging][tls][frame]") {
  LogicalPeer f; RawPair pair;
  TlsSessionSource source(std::move(pair.server), {f.sender, f.worker}, f.code, f.target);
  const auto header = wire_header(1, 9, f.code, 1, 2);
  pair.write({header.begin(), header.begin()+3});
  pair.write({header.begin()+3, header.end()});
  pair.write({'x', 0}); pair.write({255});
  const auto record = source.receive();
  REQUIRE(record.has_value());
  REQUIRE(record->envelope->sequence == 9);
  REQUIRE(record->message.topic == "x");
  REQUIRE((record->message.body == std::vector<std::uint8_t>{0,255}));
}
TEST_CASE("TLS source truncated header is terminal on connection loss", "[messaging][tls][frame]") {
  LogicalPeer f; RawPair pair;
  TlsSessionSource source(std::move(pair.server), {f.sender, f.worker}, f.code, f.target);
  pair.write({0,0,0,1});
  REQUIRE(::shutdown(pair.sockets.client.value, SHUT_WR) == 0);
  require_terminal(source);
}
TEST_CASE("TLS source truncated body is terminal on connection loss", "[messaging][tls][frame]") {
  LogicalPeer f; RawPair pair;
  TlsSessionSource source(std::move(pair.server), {f.sender, f.worker}, f.code, f.target);
  pair.write(wire_header(1, 1, f.code, 1, 3));
  pair.write({'x',0});
  REQUIRE(::shutdown(pair.sockets.client.value, SHUT_WR) == 0);
  require_terminal(source);
}
TEST_CASE("TLS framing source refuses an absent channel", "[messaging][tls][frame]") {
  LogicalPeer f;
  bool threw = false;
  try { TlsSessionSource source(nullptr, {f.sender, f.worker}, f.code, f.target); }
  catch (const std::invalid_argument&) { threw = true; }
  REQUIRE(threw);
}

TEST_CASE("TLS framing write failure is terminal without retry", "[messaging][tls][frame]") {
  LogicalPeer f;
  ChannelPair pair;
  // The host is responsible for SIGPIPE policy. Restore the original handler
  // even when an assertion throws. No handshake thread remains active here.
  struct ScopedSigpipeIgnore {
    struct sigaction previous{};
    ScopedSigpipeIgnore() {
      struct sigaction action{};
      action.sa_handler = SIG_IGN;
      REQUIRE(::sigemptyset(&action.sa_mask) == 0);
      REQUIRE(::sigaction(SIGPIPE, &action, &previous) == 0);
    }
    ~ScopedSigpipeIgnore() { (void)::sigaction(SIGPIPE, &previous, nullptr); }
  } ignore;
  REQUIRE(::shutdown(pair.sockets.client.value, SHUT_WR) == 0);
  REQUIRE_FALSE(pair.client->send(1, f.code, {"x", {1}}));
  REQUIRE(pair.client->failed());
  REQUIRE_FALSE(pair.client->send(2, f.code, {}));
}

// Slice 17C: integrate the actual authenticated wire source with the existing
// policy/replay gate. No mock verifier or caller-supplied identity evidence.
namespace {
using namespace std::chrono_literals;
using C = Capability;
using QR = QueueDispatchResult;
struct RoutedTls {
  LogicalPeer f;
  ChannelPair pair;
  TlsSessionSource source{std::move(pair.server), {f.sender, f.worker}, f.code, f.target};
  std::vector<MessageRoute> routes{{f.sender, f.target}};
  MultinodeMessageAdmission adapter{f.tree, source, source.identity(), {f.sender, f.worker}, routes};
  const Message message{std::string("a\0b", 3), {0, 255, 7}};
  void send(std::uint64_t seq) { REQUIRE(pair.client->send(seq, f.code, message)); }
  void refused(MultinodeMessageAdmission& a, DomainHandle target) {
    unsigned calls = 0;
    const bool delivered = a.try_dispatch(target, [&](const Message&) { ++calls; });
    REQUIRE(calls == 0);
    REQUIRE_FALSE(delivered);
  }
  void accepted(MultinodeMessageAdmission& a) {
    unsigned calls = 0;
    REQUIRE(a.try_dispatch(f.target, [&](const Message& actual) {
      ++calls;
      REQUIRE(actual.topic == message.topic);
      REQUIRE(actual.body == message.body);
    }));
    REQUIRE(calls == 1);
  }
};
}
TEST_CASE("TLS routed admission preserves binary data and consumes replay across adapters", "[messaging][tls][e2e]") {
  RoutedTls r;
  r.send(10); r.accepted(r.adapter);
  MultinodeMessageAdmission rebound(r.f.tree, r.source, r.source.identity(),
                                    {r.f.sender, r.f.worker}, r.routes);
  r.send(10); r.refused(rebound, r.f.target);
  r.send(9); r.refused(rebound, r.f.target);
  r.send(11); r.accepted(rebound);
  REQUIRE_FALSE(r.source.failed());
}
TEST_CASE("TLS routed admission refuses missing policy route and consumes its sequence", "[messaging][tls][e2e]") {
  RoutedTls r;
  MultinodeMessageAdmission no_route(r.f.tree, r.source, r.source.identity(), {r.f.sender, r.f.worker});
  r.send(1); r.refused(no_route, r.f.target);
  r.send(1); r.refused(r.adapter, r.f.target);
  r.send(2); r.accepted(r.adapter);
}
TEST_CASE("TLS routed admission refuses target substitution and wrong host identity", "[messaging][tls][e2e]") {
  RoutedTls r;
  const auto other = r.f.tree.create_child(r.f.tree.root()).value();
  const auto other_worker = r.f.tree.attach_worker(other).value();
  const std::vector<MessageRoute> routes{{r.f.sender, r.f.target}, {r.f.sender, other}, {other, r.f.target}};
  MultinodeMessageAdmission redirect(r.f.tree, r.source, r.source.identity(), {r.f.sender, r.f.worker}, routes);
  r.send(1); r.refused(redirect, other);
  MultinodeMessageAdmission impostor(r.f.tree, r.source, r.source.identity(), {other, other_worker}, routes);
  r.send(2); r.refused(impostor, r.f.target);
  auto foreign_session = r.source.identity();
  foreign_session.session += "-different";
  MultinodeMessageAdmission foreign(r.f.tree, r.source, foreign_session, {r.f.sender, r.f.worker}, routes);
  r.send(3); r.refused(foreign, r.f.target);
  r.send(4); r.accepted(r.adapter);
}
TEST_CASE("TLS routed admission rechecks current sender and receiver capabilities", "[messaging][tls][e2e]") {
  {
    RoutedTls r;
    r.send(1); r.accepted(r.adapter);
    r.send(2);
    REQUIRE(r.f.tree.revoke_capability(r.f.sender, C::message_send));
    r.refused(r.adapter, r.f.target);
  }
  {
    RoutedTls r;
    r.send(1); r.accepted(r.adapter);
    r.send(2);
    REQUIRE(r.f.tree.revoke_capability(r.f.target, C::message_receive));
    r.refused(r.adapter, r.f.target);
  }
}
TEST_CASE("TLS routed admission cannot retarget a stale domain binding", "[messaging][tls][e2e]") {
  RoutedTls r;
  r.send(1); r.accepted(r.adapter);
  r.send(2);
  REQUIRE(r.f.tree.stop_subtree(r.f.target));
  const auto replacement = r.f.tree.create_child(r.f.tree.root()).value();
  REQUIRE(replacement != r.f.target);
  r.refused(r.adapter, r.f.target);
  MultinodeMessageAdmission rebound(r.f.tree, r.source, r.source.identity(), {r.f.sender, r.f.worker},
                                    {{r.f.sender, replacement}});
  r.send(3); r.refused(rebound, replacement);
}
TEST_CASE("TLS routed admission reconnect does not transfer old session authorization", "[messaging][tls][e2e]") {
  RoutedTls r;
  r.send(5); r.accepted(r.adapter);
  ChannelPair fresh;
  TlsSessionSource new_source(std::move(fresh.server), {r.f.sender, r.f.worker}, r.f.code, r.f.target);
  REQUIRE(new_source.identity() != r.source.identity());
  MultinodeMessageAdmission old_binding(r.f.tree, new_source, r.source.identity(), {r.f.sender, r.f.worker}, r.routes);
  REQUIRE(fresh.client->send(1, r.f.code, r.message));
  r.refused(old_binding, r.f.target);
  MultinodeMessageAdmission new_binding(r.f.tree, new_source, new_source.identity(), {r.f.sender, r.f.worker}, r.routes);
  REQUIRE(fresh.client->send(1, r.f.code, r.message));
  r.accepted(new_binding);
  r.send(5); r.refused(r.adapter, r.f.target);
}
TEST_CASE("TLS routed admission does not retry callback exceptions or deliver after channel loss", "[messaging][tls][e2e]") {
  RoutedTls r;
  r.send(1);
  bool threw = false;
  try { (void)r.adapter.try_dispatch(r.f.target, [](const Message&) { throw std::runtime_error("callback"); }); }
  catch (const std::runtime_error& e) { threw = std::string(e.what()) == "callback"; }
  REQUIRE(threw);
  r.send(1); r.refused(r.adapter, r.f.target);
  REQUIRE(::shutdown(r.pair.sockets.client.value, SHUT_WR) == 0);
  r.refused(r.adapter, r.f.target);
  REQUIRE(r.source.failed());
  r.refused(r.adapter, r.f.target);
}
TEST_CASE("TLS authenticated routing into bounded FIFO never bypasses capacity or revocation", "[messaging][tls][e2e]") {
  RoutedTls r;
  MessageAdmissionQueue queue(r.f.tree, r.routes, {1, 1, 128});
  auto enqueue = [&](bool expected) {
    bool accepted = false;
    REQUIRE(r.adapter.try_dispatch(r.f.target, [&](const Message& msg) {
      accepted = queue.enqueue(r.f.sender, r.f.worker, r.f.target, msg);
    }));
    REQUIRE(accepted == expected);
  };
  r.send(1); enqueue(true);
  r.send(2); enqueue(false);
  unsigned calls = 0;
  REQUIRE(queue.try_dispatch([&](const QueuedMessageMetadata& meta, const Message& msg) {
    ++calls;
    REQUIRE(meta.sender.domain == r.f.sender);
    REQUIRE(meta.sender.worker == r.f.worker);
    REQUIRE(meta.target == r.f.target);
    REQUIRE(msg.body == r.message.body);
  }) == QR::delivered);
  REQUIRE(calls == 1);
  r.send(2); r.refused(r.adapter, r.f.target); // backpressure is not retry authority
  r.send(3); enqueue(true);
  REQUIRE(r.f.tree.revoke_capability(r.f.target, C::message_receive));
  REQUIRE(queue.try_dispatch([&](const QueuedMessageMetadata&, const Message&) { ++calls; }) == QR::rejected);
  REQUIRE(calls == 1);
  REQUIRE(queue.try_dispatch([](const QueuedMessageMetadata&, const Message&) {}) == QR::empty);
}
#ifdef ECHO_CHILD_PATH
TEST_CASE("Host routes actual process response through TLS policy and local FIFO", "[messaging][tls][e2e][process]") {
  RoutedTls r;
  LogicalPeer local;
  Workers::process::ProcessSpec spec; spec.legacy_request_reply = true;
  spec.executable = ECHO_CHILD_PATH;
  spec.arguments = {"message-identity-a"};
  Workers::process::ProcessWorker child(spec);
  REQUIRE(child.start());
  ProcessMessageAdmission origin(local.tree, child, {local.sender, local.worker}, 1, {{local.sender, local.target}});
  const std::array request{std::byte{0}, std::byte{255}, std::byte{42}};
  REQUIRE(origin.request_and_deliver(local.target, std::string("t\0x",3), request,
      [&](const MessageIdentity& sender, const Message& msg) {
        REQUIRE(sender.domain == local.sender);
        REQUIRE(sender.worker == local.worker);
        REQUIRE(r.pair.client->send(1, r.f.code, msg));
      }));
  MessageAdmissionQueue queue(r.f.tree, r.routes, {1, 1, 128});
  REQUIRE(r.adapter.try_dispatch(r.f.target, [&](const Message& msg) {
    REQUIRE(queue.enqueue(r.f.sender, r.f.worker, r.f.target, msg));
  }));
  unsigned calls = 0;
  REQUIRE(queue.try_dispatch([&](const QueuedMessageMetadata& meta, const Message& msg) {
    ++calls;
    REQUIRE(meta.sender.domain == r.f.sender); // remote host mapping, not foreign handle
    REQUIRE(meta.sender.worker == r.f.worker);
    REQUIRE(meta.target == r.f.target);
    REQUIRE(msg.topic == std::string("t\0x",3));
    REQUIRE((msg.body == std::vector<std::uint8_t>{0,255,42}));
  }) == QR::delivered);
  REQUIRE(calls == 1);
}
#endif

// Time-dependent contracts use generous observation margins relative to the
// configured frame budget, explicit async completion, and finite socket
// timeouts as a test safety net. No concurrent access to the same SSL object.
TEST_CASE("TLS frame deadline must be positive", "[messaging][tls][deadline]") {
  auto server = server_options();
  server.frame_timeout = 0ms;
  REQUIRE_FALSE(exchange(client_options(), server).server.has_value());
}
TEST_CASE("TLS idle receive obeys frame deadline before longer socket timeout", "[messaging][tls][deadline]") {
  LogicalPeer f;
  auto opts = server_options(); opts.frame_timeout = 250ms;
  RawPair pair(opts);
  TlsSessionSource source(std::move(pair.server), {f.sender, f.worker}, f.code, f.target);
  std::promise<void> started;
  auto ready = started.get_future();
  auto result = std::async(std::launch::async, [&] { started.set_value(); return source.receive(); });
  ready.get();
  const bool bounded = result.wait_for(1200ms) == std::future_status::ready;
  const auto record = result.get(); // always join, even when RED
  REQUIRE_FALSE(record.has_value());
  REQUIRE(source.failed());
  REQUIRE(bounded);
}
TEST_CASE("TLS trickled header topic and body share one absolute receive deadline", "[messaging][tls][deadline]") {
  LogicalPeer f;
  auto opts = server_options(); opts.frame_timeout = 500ms;
  RawPair pair(opts);
  TlsSessionSource source(std::move(pair.server), {f.sender, f.worker}, f.code, f.target);
  const auto header = wire_header(1, 1, f.code, 1, 1);
  pair.write({header.begin(), header.begin()+3});
  std::promise<void> started;
  auto ready = started.get_future();
  auto result = std::async(std::launch::async, [&] { started.set_value(); return source.receive(); });
  ready.get();
  if (result.wait_for(250ms) != std::future_status::ready) pair.write({header.begin()+3, header.end()});
  if (result.wait_for(250ms) != std::future_status::ready) pair.write({'x'});
  if (result.wait_for(250ms) != std::future_status::ready) pair.write({42});
  const auto record = result.get();
  REQUIRE_FALSE(record.has_value());
  REQUIRE(source.failed());
  REQUIRE_FALSE(source.receive().has_value());
}
TEST_CASE("TLS blocked writer obeys frame deadline under real TCP backpressure", "[messaging][tls][deadline]") {
  LogicalPeer f;
  auto opts = client_options(); opts.frame_timeout = 250ms;
  ChannelPair pair(opts, server_options(), true);
  const Message maximum{"", std::vector<std::uint8_t>(128*1024, 0xab)};
  std::promise<void> started;
  auto ready = started.get_future();
  auto result = std::async(std::launch::async, [&] { started.set_value(); return pair.client->send(1, f.code, maximum); });
  ready.get();
  const bool bounded = result.wait_for(1200ms) == std::future_status::ready;
  const bool sent = result.get();
  REQUIRE_FALSE(sent);
  REQUIRE(pair.client->failed());
  REQUIRE_FALSE(pair.client->send(2, f.code, {}));
  REQUIRE(bounded);
}
TEST_CASE("TLS timely frames remain usable with a short deadline", "[messaging][tls][deadline]") {
  LogicalPeer f;
  auto client = client_options(); client.frame_timeout = 500ms;
  auto server = server_options(); server.frame_timeout = 500ms;
  ChannelPair pair(client, server);
  TlsSessionSource source(std::move(pair.server), {f.sender, f.worker}, f.code, f.target);
  for (std::uint64_t seq = 1; seq <= 2; ++seq) {
    REQUIRE(pair.client->send(seq, f.code, {"ok", {1, 2}}));
    const auto record = source.receive();
    REQUIRE(record.has_value());
    REQUIRE(record->envelope->sequence == seq);
  }
  REQUIRE_FALSE(source.failed());
}

// v0.9.0-dev Slice 01: the TLS handshake has its own absolute budget.
// Socket timeouts remain a safety net so the genuine RED always joins.
TEST_CASE("TLS handshake refuses zero server deadline", "[messaging][tls][hardening]") {
  auto server = server_options();
  server.handshake_timeout = 0ms;
  REQUIRE_FALSE(exchange(client_options(), server).server.has_value());
}
TEST_CASE("TLS handshake refuses negative client deadline", "[messaging][tls][hardening]") {
  auto client = client_options();
  client.handshake_timeout = -1ms;
  REQUIRE_FALSE(exchange(client, server_options()).client.has_value());
}
TEST_CASE("TLS idle handshake on server obeys independent absolute budget", "[messaging][tls][hardening]") {
  TcpPair sockets;
  auto opts = server_options();
  opts.handshake_timeout = 250ms;
  std::promise<void> started;
  auto ready = started.get_future();
  auto result = std::async(std::launch::async, [&] {
    started.set_value();
    return TlsAuthenticatedChannel::authenticate(sockets.server.value, TlsChannelRole::server, opts);
  });
  ready.get();
  const bool bounded = result.wait_for(1200ms) == std::future_status::ready;
  auto channel = result.get();
  REQUIRE_FALSE(channel);
  REQUIRE(bounded);
}
TEST_CASE("TLS idle handshake on client obeys independent absolute budget", "[messaging][tls][hardening]") {
  TcpPair sockets;
  auto opts = client_options();
  opts.handshake_timeout = 250ms;
  std::promise<void> started;
  auto ready = started.get_future();
  auto result = std::async(std::launch::async, [&] {
    started.set_value();
    return TlsAuthenticatedChannel::authenticate(sockets.client.value, TlsChannelRole::client, opts);
  });
  ready.get();
  const bool bounded = result.wait_for(1200ms) == std::future_status::ready;
  auto channel = result.get();
  REQUIRE_FALSE(channel);
  REQUIRE(bounded);
}
TEST_CASE("TLS incomplete handshake record cannot renew the server budget", "[messaging][tls][hardening]") {
  TcpPair sockets;
  auto opts = server_options();
  opts.handshake_timeout = 500ms;
  // Valid record prefix with an intentionally incomplete body. The peer
  // never completes a ClientHello. Only the local loopback fixture is used.
  const std::array<unsigned char, 5> prefix{0x16, 0x03, 0x01, 0x00, 0x20};
  REQUIRE(::send(sockets.client.value, prefix.data(), prefix.size(), MSG_NOSIGNAL) ==
          static_cast<ssize_t>(prefix.size()));
  std::promise<void> started;
  auto ready = started.get_future();
  auto result = std::async(std::launch::async, [&] {
    started.set_value();
    return TlsAuthenticatedChannel::authenticate(sockets.server.value, TlsChannelRole::server, opts);
  });
  ready.get();
  const unsigned char partial = 0x01;
  for (int i = 0; i < 4; ++i) {
    if (result.wait_for(250ms) == std::future_status::ready) break;
    REQUIRE(::send(sockets.client.value, &partial, 1, MSG_NOSIGNAL) == 1);
  }
  const bool bounded = result.wait_for(250ms) == std::future_status::ready;
  auto channel = result.get();
  REQUIRE_FALSE(channel);
  REQUIRE(bounded);
}
TEST_CASE("TLS valid mutual authentication succeeds within independent handshake budget", "[messaging][tls][hardening]") {
  auto client = client_options();
  auto server = server_options();
  client.handshake_timeout = 1000ms;
  server.handshake_timeout = 1000ms;
  const auto r = exchange(client, server);
  REQUIRE(r.client.has_value());
  REQUIRE(r.server.has_value());
  REQUIRE(r.client->peer == "server.example.test");
  REQUIRE(r.server->peer == "client.example.test");
}

// v0.9.0-dev Slice 02: descriptor lifetime and SIGPIPE isolation.
namespace {
// A duplicate shares O_NONBLOCK and shutdown state, not the descriptor
// number or close-on-exec flag. The host may close its own descriptor.
void replace_host_fd_with_file(Fd& original) {
  Fd file(::open("/dev/null", O_RDWR | O_CLOEXEC));
  REQUIRE(::dup3(file.value, original.value, O_CLOEXEC) == original.value);
}
bool peer_retired(int fd) {
  pollfd descriptor{fd, POLLIN, 0};
  if (::poll(&descriptor, 1, 700) <= 0) return false;
  unsigned char byte{};
  const auto count = ::recv(fd, &byte, 1, MSG_DONTWAIT);
  return count == 0 || (count < 0 && errno == ECONNRESET);
}
std::vector<int> descriptors_for_socket(int fd) {
  struct stat expected{};
  REQUIRE(::fstat(fd, &expected) == 0);
  std::vector<int> matches;
  for (const auto& entry : std::filesystem::directory_iterator("/proc/self/fd")) {
    const int candidate = std::stoi(entry.path().filename().string());
    struct stat actual{};
    if (::fstat(candidate, &actual) == 0 && actual.st_dev == expected.st_dev &&
        actual.st_ino == expected.st_ino && S_ISSOCK(actual.st_mode)) matches.push_back(candidate);
  }
  return matches;
}
struct ScopedBlockedSigpipe {
  sigset_t set{}, old{};
  ScopedBlockedSigpipe() {
    REQUIRE(::sigemptyset(&set) == 0);
    REQUIRE(::sigaddset(&set, SIGPIPE) == 0);
    REQUIRE(::pthread_sigmask(SIG_BLOCK, &set, &old) == 0);
  }
  bool pending() const {
    sigset_t signals{};
    REQUIRE(::sigpending(&signals) == 0);
    return ::sigismember(&signals, SIGPIPE) == 1;
  }
  ~ScopedBlockedSigpipe() {
    // Never leave a test-generated pending signal to escape on mask restore.
    const timespec zero{};
    while (::sigtimedwait(&set, nullptr, &zero) == SIGPIPE) {}
    (void)::pthread_sigmask(SIG_SETMASK, &old, nullptr);
  }
};
}
TEST_CASE("TLS socket rejects a regular descriptor without mutating its flags", "[messaging][tls][lifecycle]") {
  Fd file(::open("/dev/null", O_RDWR | O_CLOEXEC));
  const int before = ::fcntl(file.value, F_GETFL);
  REQUIRE(before >= 0);
  REQUIRE_FALSE(TlsAuthenticatedChannel::authenticate(file.value, TlsChannelRole::server, server_options()));
  REQUIRE(::fcntl(file.value, F_GETFL) == before);
}
TEST_CASE("TLS socket rejects a listening descriptor without mutating its flags", "[messaging][tls][lifecycle]") {
  TcpPair sockets;
  const int before = ::fcntl(sockets.listener.value, F_GETFL);
  REQUIRE(before >= 0);
  REQUIRE_FALSE(TlsAuthenticatedChannel::authenticate(sockets.listener.value, TlsChannelRole::server, server_options()));
  REQUIRE(::fcntl(sockets.listener.value, F_GETFL) == before);
}
TEST_CASE("TLS socket rejects an unconnected stream without mutating its flags", "[messaging][tls][lifecycle]") {
  ScopedBlockedSigpipe blocked;
  Fd socket(::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0));
  const int before = ::fcntl(socket.value, F_GETFL);
  REQUIRE(before >= 0);
  REQUIRE_FALSE(TlsAuthenticatedChannel::authenticate(socket.value, TlsChannelRole::client, client_options()));
  REQUIRE(::fcntl(socket.value, F_GETFL) == before);
}
TEST_CASE("TLS socket rejects a closed descriptor", "[messaging][tls][lifecycle]") {
  ScopedBlockedSigpipe blocked;
  Fd socket(::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0));
  const int closed = std::exchange(socket.value, -1);
  REQUIRE(::close(closed) == 0);
  REQUIRE_FALSE(TlsAuthenticatedChannel::authenticate(closed, TlsChannelRole::client, client_options()));
}
TEST_CASE("TLS channel owns exactly one close-on-exec duplicate and releases it", "[messaging][tls][lifecycle]") {
  ChannelPair pair;
  const int host = pair.sockets.client.value;
  const auto descriptors = descriptors_for_socket(host);
  REQUIRE(descriptors.size() == 2);
  const int owned = descriptors[0] == host ? descriptors[1] : descriptors[0];
  REQUIRE(owned != host);
  const int flags = ::fcntl(owned, F_GETFD);
  REQUIRE(flags >= 0);
  REQUIRE((flags & FD_CLOEXEC) != 0);
  pair.client.reset();
  REQUIRE(::fcntl(host, F_GETFD) >= 0);
  REQUIRE(descriptors_for_socket(host).size() == 1);
}
TEST_CASE("TLS sender cannot be redirected by host descriptor reuse", "[messaging][tls][lifecycle]") {
  LogicalPeer f;
  auto server = server_options();
  server.frame_timeout = 500ms;
  ChannelPair pair(client_options(), server);
  TlsSessionSource source(std::move(pair.server), {f.sender, f.worker}, f.code, f.target);
  replace_host_fd_with_file(pair.sockets.client);
  REQUIRE(pair.client->send(1, f.code, {"owned", {1, 2}}));
  const auto record = source.receive();
  REQUIRE(record.has_value());
  REQUIRE(record->message.topic == "owned");
  REQUIRE((record->message.body == std::vector<std::uint8_t>{1, 2}));
  pair.client.reset();
  REQUIRE(::fcntl(pair.sockets.client.value, F_GETFD) >= 0);
}
TEST_CASE("TLS receiver keeps its original connection after host descriptor reuse", "[messaging][tls][lifecycle]") {
  LogicalPeer f;
  ChannelPair pair;
  TlsSessionSource source(std::move(pair.server), {f.sender, f.worker}, f.code, f.target);
  REQUIRE(pair.client->send(1, f.code, {"owned", {3}}));
  replace_host_fd_with_file(pair.sockets.server);
  const auto record = source.receive();
  REQUIRE(record.has_value());
  REQUIRE(record->message.topic == "owned");
  REQUIRE_FALSE(source.failed());
}
TEST_CASE("TLS channel destruction retires the stream while leaving host fd open", "[messaging][tls][lifecycle]") {
  ChannelPair pair;
  pair.client.reset();
  REQUIRE(::fcntl(pair.sockets.client.value, F_GETFD) >= 0);
  REQUIRE(peer_retired(pair.sockets.server.value));
}
TEST_CASE("TLS malformed frame immediately retires the underlying stream", "[messaging][tls][lifecycle]") {
  LogicalPeer f;
  RawPair pair;
  TlsSessionSource source(std::move(pair.server), {f.sender, f.worker}, f.code, f.target);
  pair.write(wire_header(99, 1, f.code, 0, 0));
  require_terminal(source);
  REQUIRE(::fcntl(pair.sockets.server.value, F_GETFD) >= 0);
  REQUIRE(peer_retired(pair.sockets.client.value));
  REQUIRE(descriptors_for_socket(pair.sockets.server.value).size() == 1);
}
TEST_CASE("TLS handshake timeout retires the stream without closing host descriptor", "[messaging][tls][lifecycle]") {
  TcpPair sockets;
  auto opts = server_options();
  opts.handshake_timeout = 100ms;
  REQUIRE_FALSE(TlsAuthenticatedChannel::authenticate(sockets.server.value, TlsChannelRole::server, opts));
  REQUIRE(::fcntl(sockets.server.value, F_GETFD) >= 0);
  REQUIRE(peer_retired(sockets.client.value));
  REQUIRE(descriptors_for_socket(sockets.server.value).size() == 1);
}
TEST_CASE("TLS write failure does not generate a new pending SIGPIPE", "[messaging][tls][lifecycle]") {
  LogicalPeer f;
  ChannelPair pair;
  ScopedBlockedSigpipe blocked;
  REQUIRE_FALSE(blocked.pending());
  REQUIRE(::shutdown(pair.sockets.client.value, SHUT_WR) == 0);
  REQUIRE_FALSE(pair.client->send(1, f.code, {"x", {1}}));
  REQUIRE(pair.client->failed());
  REQUIRE_FALSE(blocked.pending());
}
TEST_CASE("TLS write failure preserves a preexisting pending SIGPIPE and thread mask", "[messaging][tls][lifecycle]") {
  LogicalPeer f;
  ChannelPair pair;
  ScopedBlockedSigpipe blocked;
  REQUIRE(::raise(SIGPIPE) == 0);
  REQUIRE(blocked.pending());
  REQUIRE(::shutdown(pair.sockets.client.value, SHUT_WR) == 0);
  REQUIRE_FALSE(pair.client->send(1, f.code, {"x", {1}}));
  REQUIRE(blocked.pending());
  sigset_t current{};
  REQUIRE(::pthread_sigmask(SIG_SETMASK, nullptr, &current) == 0);
  REQUIRE(::sigismember(&current, SIGPIPE) == 1);
}
TEST_CASE("TLS write failure returns normally under default SIGPIPE disposition", "[messaging][tls][lifecycle]") {
  LogicalPeer f;
  ChannelPair pair;
  REQUIRE(::shutdown(pair.sockets.client.value, SHUT_WR) == 0);
  // No fixture threads are active at fork; the child uses _exit and does not
  // run Catch assertions or C++ destructors. Parent always reaps the child.
  const pid_t child = ::fork();
  REQUIRE(child >= 0);
  if (child == 0) {
    ::alarm(3);
    struct sigaction action{};
    action.sa_handler = SIG_DFL;
    if (::sigemptyset(&action.sa_mask) != 0 || ::sigaction(SIGPIPE, &action, nullptr) != 0) ::_exit(2);
    sigset_t set{};
    if (::sigemptyset(&set) != 0 || ::sigaddset(&set, SIGPIPE) != 0 ||
        ::pthread_sigmask(SIG_UNBLOCK, &set, nullptr) != 0) ::_exit(2);
    const bool sent = pair.client->send(1, f.code, {"x", {1}});
    struct sigaction after{};
    if (::sigaction(SIGPIPE, nullptr, &after) != 0) ::_exit(3);
    sigset_t mask{};
    if (::pthread_sigmask(SIG_SETMASK, nullptr, &mask) != 0) ::_exit(3);
    ::_exit(!sent && pair.client->failed() && after.sa_handler == SIG_DFL &&
        ::sigismember(&mask, SIGPIPE) == 0 ? 0 : 4);
  }
  int status = 0;
  pid_t waited;
  do { waited = ::waitpid(child, &status, 0); } while (waited < 0 && errno == EINTR);
  REQUIRE(waited == child);
  REQUIRE(WIFEXITED(status));
  REQUIRE(WEXITSTATUS(status) == 0);
}
TEST_CASE("TLS handshake failure does not generate a new pending SIGPIPE", "[messaging][tls][lifecycle]") {
  TcpPair sockets;
  ScopedBlockedSigpipe blocked;
  REQUIRE_FALSE(blocked.pending());
  REQUIRE(::shutdown(sockets.client.value, SHUT_WR) == 0);
  REQUIRE_FALSE(TlsAuthenticatedChannel::authenticate(sockets.client.value, TlsChannelRole::client, client_options()));
  REQUIRE_FALSE(blocked.pending());
}
TEST_CASE("TLS socket rejects connected non-TCP streams without mutating flags", "[messaging][tls][lifecycle]") {
  int pair[2]{};
  REQUIRE(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair) == 0);
  Fd a(pair[0]), b(pair[1]);
  const int before = ::fcntl(a.value, F_GETFL);
  REQUIRE(before >= 0);
  auto opts = server_options();
  opts.handshake_timeout = 100ms;
  REQUIRE_FALSE(TlsAuthenticatedChannel::authenticate(a.value, TlsChannelRole::server, opts));
  REQUIRE(::fcntl(a.value, F_GETFL) == before);
}
TEST_CASE("TLS invalid local credential configuration leaves connection available to host", "[messaging][tls][lifecycle]") {
  TcpPair sockets;
  auto invalid = server_options();
  invalid.private_key_pem = pem("missing");
  const int before = ::fcntl(sockets.server.value, F_GETFL);
  REQUIRE(before >= 0);
  REQUIRE_FALSE(TlsAuthenticatedChannel::authenticate(sockets.server.value, TlsChannelRole::server, invalid));
  REQUIRE(::fcntl(sockets.server.value, F_GETFL) == before);
  auto accepted = std::async(std::launch::async, [&] {
    return TlsAuthenticatedChannel::authenticate(sockets.server.value, TlsChannelRole::server, server_options());
  });
  auto outgoing = TlsAuthenticatedChannel::authenticate(sockets.client.value, TlsChannelRole::client, client_options());
  auto incoming = accepted.get();
  REQUIRE(outgoing);
  REQUIRE(incoming);
}

// The TLS stream must not be consumed by a reentrant adapter during callback.
// This also verifies that a busy rejection is nonterminal at the wire boundary.
TEST_CASE("TLS routed source refuses nested rebound dispatch without consuming the next frame", "[messaging][tls][concurrency]") {
  RoutedTls r;
  MultinodeMessageAdmission rebound(r.f.tree, r.source, r.source.identity(),
                                    {r.f.sender, r.f.worker}, r.routes);
  r.send(1);
  r.send(2);
  bool nested = true;
  unsigned calls = 0;
  REQUIRE(r.adapter.try_dispatch(r.f.target, [&](const Message&) {
    nested = rebound.try_dispatch(r.f.target, [&](const Message&) { ++calls; });
  }));
  REQUIRE_FALSE(nested);
  REQUIRE(calls == 0);
  REQUIRE_FALSE(r.source.failed());
  r.accepted(rebound);
  r.send(2);
  r.refused(r.adapter, r.f.target);
  r.send(3);
  r.accepted(r.adapter);
  REQUIRE_FALSE(r.source.failed());
}

TEST_CASE("TLS routed source refuses a concurrent rebound dispatch during callback", "[messaging][tls][concurrency]") {
  RoutedTls r;
  MultinodeMessageAdmission rebound(r.f.tree, r.source, r.source.identity(),
                                    {r.f.sender, r.f.worker}, r.routes);
  r.send(1);
  r.send(1); // Replay is rejected before the tree gate even without source exclusion.
  r.send(2);
  std::promise<void> entered, release;
  auto entry = entered.get_future();
  auto resume = release.get_future();
  auto first = std::async(std::launch::async, [&] {
    return r.adapter.try_dispatch(r.f.target, [&](const Message&) { entered.set_value(); if (resume.wait_for(3s) != std::future_status::ready) throw std::runtime_error("test release deadline"); });
  });
  const bool started = entry.wait_for(2s) == std::future_status::ready;
  if (!started) { release.set_value(); (void)first.get(); FAIL("TLS callback did not start"); }
  auto second = std::async(std::launch::async, [&] {
    return rebound.try_dispatch(r.f.target, [](const Message&) {});
  });
  const bool prompt = second.wait_for(500ms) == std::future_status::ready;
  release.set_value();
  const bool delivered = first.get();
  const bool overlapping = second.get();
  REQUIRE(prompt);
  REQUIRE(delivered);
  REQUIRE_FALSE(overlapping);
  // The competing call must not have consumed the replay frame. The first
  // subsequent dispatch rejects that replay; the next delivers sequence 2.
  const bool replay_delivered = rebound.try_dispatch(r.f.target, [](const Message&) {});
  REQUIRE_FALSE(replay_delivered);
  r.accepted(rebound);
  REQUIRE_FALSE(r.source.failed());
}

TEST_CASE("TLS and local FIFO discard stale sender snapshots without invalidating sibling traffic", "[messaging][tls][lifecycle]") {
  RoutedTls r;
  const auto sibling = r.f.tree.create_child(r.f.tree.root()).value();
  const auto worker = r.f.tree.attach_worker(sibling).value();
  MessageAdmissionQueue queue(r.f.tree, {{r.f.sender,r.f.target},{sibling,r.f.target}});
  r.send(1);
  REQUIRE(r.adapter.try_dispatch(r.f.target,[&](const Message& msg) {
    REQUIRE(queue.enqueue(r.f.sender,r.f.worker,r.f.target,msg));
  }));
  REQUIRE(queue.enqueue(sibling,worker,r.f.target,r.message));
  r.send(2);
  REQUIRE(r.f.tree.stop_subtree(r.f.sender));
  const auto replacement = r.f.tree.create_child(r.f.tree.root()).value();
  REQUIRE(replacement != r.f.sender);
  REQUIRE(r.f.tree.attach_worker(replacement).value() != r.f.worker);
  r.refused(r.adapter,r.f.target);
  int calls = 0;
  auto deliver = [&](const QueuedMessageMetadata& meta,const Message& msg) {
    ++calls; REQUIRE(meta.sender.domain == sibling); REQUIRE(meta.sender.worker == worker);
    REQUIRE(msg.body == r.message.body);
  };
  REQUIRE(queue.try_dispatch(deliver) == QR::rejected);
  REQUIRE(calls == 0);
  REQUIRE(queue.try_dispatch(deliver) == QR::delivered);
  REQUIRE(calls == 1); REQUIRE(queue.try_dispatch(deliver) == QR::empty);
}

TEST_CASE("TLS routed FIFO aggregate byte saturation is not replay retry authority", "[messaging][tls][bounds][hardening]") {
  RoutedTls r;
  MessageAdmissionQueue queue(r.f.tree, r.routes, {8, 8, 128, r.message.topic.size() + r.message.body.size()});
  auto enqueue = [&](bool expected) {
    bool queued = false;
    REQUIRE(r.adapter.try_dispatch(r.f.target, [&](const Message& msg) {
      queued = queue.enqueue(r.f.sender, r.f.worker, r.f.target, msg);
    }));
    REQUIRE(queued == expected);
  };
  r.send(1); enqueue(true);
  r.send(2); enqueue(false);
  REQUIRE(queue.try_dispatch([&](const QueuedMessageMetadata&, const Message& msg) {
    REQUIRE(msg.topic == r.message.topic); REQUIRE(msg.body == r.message.body);
  }) == QR::delivered);
  r.send(2); r.refused(r.adapter, r.f.target);
  r.send(3); enqueue(true);
  REQUIRE(queue.try_dispatch([](const QueuedMessageMetadata&, const Message&) {}) == QR::delivered);
  REQUIRE(queue.try_dispatch([](const QueuedMessageMetadata&, const Message&) {}) == QR::empty);
  REQUIRE_FALSE(r.source.failed());
}
TEST_CASE("TLS authenticated session obeys aggregate replay identity budget", "[messaging][tls][bounds][hardening]") {
  LogicalPeer f;
  ChannelPair pair;
  const auto& id = pair.server->identity();
  const auto bytes = id.trust_root.size() + id.peer.size() + id.session.size();
  REQUIRE(bytes > 0);
  TlsSessionSource source(std::move(pair.server), {f.sender, f.worker}, f.code, f.target, {8, 4096, bytes - 1});
  MultinodeMessageAdmission a(f.tree, source, source.identity(), {f.sender, f.worker}, {{f.sender, f.target}});
  REQUIRE(pair.client->send(1, f.code, {"q", {1}}));
  unsigned calls = 0;
  REQUIRE_FALSE(a.try_dispatch(f.target, [&](const Message&) { ++calls; }));
  REQUIRE(calls == 0);
  REQUIRE_FALSE(source.failed());
  REQUIRE(pair.client->send(2, f.code, {"q", {2}}));
  REQUIRE_FALSE(a.try_dispatch(f.target, [&](const Message&) { ++calls; }));
  REQUIRE(calls == 0);
}

TEST_CASE("TLS forwarding preserves verified bytes and rejects stale queued identities", "[messaging][tls][routing]") {
  RoutedTls r;
  MessageAdmissionQueue queue(r.f.tree,r.routes);
  r.send(1);
  REQUIRE(r.adapter.try_enqueue(r.f.target,queue));
  REQUIRE(queue.try_dispatch([&](const QueuedMessageMetadata& meta,const Message& msg) {
    REQUIRE(meta.sender.domain == r.f.sender); REQUIRE(meta.sender.worker == r.f.worker);
    REQUIRE(meta.target == r.f.target); REQUIRE_FALSE(meta.broker.has_value());
    REQUIRE(msg.topic == r.message.topic); REQUIRE(msg.body == r.message.body);
  }) == QR::delivered);
  r.send(2); REQUIRE(r.adapter.try_enqueue(r.f.target,queue));
  REQUIRE(r.f.tree.revoke_capability(r.f.sender,C::message_send));
  int calls = 0;
  REQUIRE(queue.try_dispatch([&](const QueuedMessageMetadata&,const Message&) { ++calls; }) == QR::rejected);
  REQUIRE(calls == 0);
  r.send(3); REQUIRE_FALSE(r.adapter.try_enqueue(r.f.target,queue));
  REQUIRE(queue.try_dispatch([](const QueuedMessageMetadata&,const Message&) {}) == QR::empty);
  REQUIRE_FALSE(r.source.failed());
}
TEST_CASE("TLS forwarding reports FIFO capacity denial and spends its sequence", "[messaging][tls][routing]") {
  RoutedTls r;
  MessageAdmissionQueue queue(r.f.tree,r.routes,{1,1,128,6});
  r.send(1); REQUIRE(r.adapter.try_enqueue(r.f.target,queue));
  r.send(2); REQUIRE_FALSE(r.adapter.try_enqueue(r.f.target,queue));
  REQUIRE(queue.try_dispatch([](const QueuedMessageMetadata&,const Message&) {}) == QR::delivered);
  r.send(2); REQUIRE_FALSE(r.adapter.try_enqueue(r.f.target,queue));
  REQUIRE(queue.try_dispatch([](const QueuedMessageMetadata&,const Message&) {}) == QR::empty);
  r.send(3); REQUIRE(r.adapter.try_enqueue(r.f.target,queue));
  REQUIRE(queue.try_dispatch([](const QueuedMessageMetadata&,const Message&) {}) == QR::delivered);
  REQUIRE_FALSE(r.source.failed());
}
TEST_CASE("TLS forwarding cannot redirect a frame to an authorized alternate target", "[messaging][tls][routing]") {
  RoutedTls r;
  auto alternate = r.f.tree.create_child(r.f.tree.root()).value();
  const std::vector<MessageRoute> routes{{r.f.sender,r.f.target},{r.f.sender,alternate}};
  MultinodeMessageAdmission adapter(r.f.tree,r.source,r.source.identity(),{r.f.sender,r.f.worker},routes);
  MessageAdmissionQueue queue(r.f.tree,routes);
  r.send(1); REQUIRE_FALSE(adapter.try_enqueue(alternate,queue));
  REQUIRE(queue.try_dispatch([](const QueuedMessageMetadata&,const Message&) {}) == QR::empty);
  r.send(2); REQUIRE(adapter.try_enqueue(r.f.target,queue));
  REQUIRE(queue.try_dispatch([&](const QueuedMessageMetadata& meta,const Message&) {
    REQUIRE(meta.target == r.f.target);
  }) == QR::delivered);
}
TEST_CASE("TLS forwarding refuses foreign FIFO and preserves the pending authenticated frame", "[messaging][tls][routing]") {
  RoutedTls r;
  LogicalPeer foreign;
  MessageAdmissionQueue wrong(foreign.tree,{{foreign.sender,foreign.target}}), right(r.f.tree,r.routes);
  r.send(1); REQUIRE_FALSE(r.adapter.try_enqueue(r.f.target,wrong));
  REQUIRE(wrong.try_dispatch([](const QueuedMessageMetadata&,const Message&) {}) == QR::empty);
  REQUIRE(r.adapter.try_enqueue(r.f.target,right));
  REQUIRE(right.try_dispatch([&](const QueuedMessageMetadata& meta,const Message& msg) {
    REQUIRE(meta.sender.domain == r.f.sender); REQUIRE(meta.sender.worker == r.f.worker);
    REQUIRE(meta.target == r.f.target); REQUIRE(msg.body == r.message.body);
  }) == QR::delivered);
  REQUIRE_FALSE(r.source.failed());
}
#ifdef ECHO_CHILD_PATH
TEST_CASE("Integrated local process pool and TLS forwarding share one exact tree FIFO", "[messaging][tls][routing][process]") {
  RoutedTls r;
  const auto local = r.f.tree.create_child(r.f.tree.root()).value();
  const auto local_worker = r.f.tree.attach_worker(local).value();
  const auto pooled = r.f.tree.create_child(r.f.tree.root()).value();
  const auto pool_worker = r.f.tree.attach_worker(pooled).value();
  const std::vector<MessageRoute> routes{{r.f.sender,r.f.target},{local,r.f.target},{pooled,r.f.target}};
  MessageAdmissionQueue queue(r.f.tree,routes);
  Workers::process::ProcessSpec spec; spec.legacy_request_reply = true;
  spec.executable = ECHO_CHILD_PATH;
  spec.arguments = {"message-identity-a"};
  Workers::process::ProcessWorker child(spec);
  Workers::process::ProcessPool pool{{spec}};
  REQUIRE(child.start()); REQUIRE(pool.start());
  ProcessMessageAdmission direct(r.f.tree,child,{local,local_worker},1,routes);
  ProcessPoolMessageAdmission from_pool(r.f.tree,pool,0,{pooled,pool_worker},1,routes);
  auto thread = std::async(std::launch::async,[&] { return queue.enqueue(local,local_worker,r.f.target,{"local",{9}}); });
  REQUIRE(thread.get());
  const std::array request{std::byte{0},std::byte{255},std::byte{42}};
  REQUIRE(direct.request_and_enqueue(r.f.target,"direct",request,queue));
  r.send(1); REQUIRE(r.adapter.try_enqueue(r.f.target,queue));
  REQUIRE(from_pool.request_and_enqueue(r.f.target,"pool",request,queue));
  const auto verify = [&](MessageIdentity id,const Message& expected) {
    unsigned calls = 0;
    REQUIRE(queue.try_dispatch([&](const QueuedMessageMetadata& meta,const Message& msg) {
      ++calls;
      REQUIRE(meta.sender.domain == id.domain); REQUIRE(meta.sender.worker == id.worker);
      REQUIRE(meta.target == r.f.target); REQUIRE_FALSE(meta.broker.has_value());
      REQUIRE(msg.topic == expected.topic); REQUIRE(msg.body == expected.body);
    }) == QR::delivered);
    REQUIRE(calls == 1);
  };
  verify({local,local_worker},{"local",{9}});
  verify({local,local_worker},{"direct",{0,255,42}});
  verify({r.f.sender,r.f.worker},r.message);
  verify({pooled,pool_worker},{"pool",{0,255,42}});
  REQUIRE(queue.try_dispatch([](const QueuedMessageMetadata&,const Message&) {}) == QR::empty);
}
#endif

// Slice 09 adversarial characterizations at the integrated TLS/FIFO boundary.
TEST_CASE("HARD09 truncated TLS topic cannot produce evidence or a queued message", "[messaging][tls][hardening]") {
  LogicalPeer f; RawPair pair;
  const std::vector<MessageRoute> routes{{f.sender,f.target}};
  TlsSessionSource source(std::move(pair.server), {f.sender,f.worker}, f.code,f.target);
  MultinodeMessageAdmission adapter(f.tree,source,source.identity(),{f.sender,f.worker},routes);
  MessageAdmissionQueue queue(f.tree,routes);
  pair.write(wire_header(1,1,f.code,5,0));
  pair.write({'x',0});
  REQUIRE(::shutdown(pair.sockets.client.value,SHUT_WR) == 0);
  REQUIRE_FALSE(adapter.try_enqueue(f.target,queue));
  REQUIRE(source.failed());
  REQUIRE_FALSE(adapter.try_enqueue(f.target,queue));
  REQUIRE(queue.try_dispatch([](const QueuedMessageMetadata&,const Message&) {}) == QR::empty);
}
TEST_CASE("HARD09 TLS callback exception after FIFO commit does not grant replay or duplicate delivery", "[messaging][tls][hardening]") {
  RoutedTls r;
  MessageAdmissionQueue queue(r.f.tree,r.routes,{1,1,128,6});
  r.send(1);
  bool threw = false;
  try {
    (void)r.adapter.try_dispatch(r.f.target,[&](const Message& message) {
      REQUIRE(queue.enqueue(r.f.sender,r.f.worker,r.f.target,message));
      throw std::runtime_error("after FIFO commit");
    });
  } catch (const std::runtime_error& e) { threw = std::string(e.what()) == "after FIFO commit"; }
  REQUIRE(threw);
  unsigned calls = 0;
  REQUIRE(queue.try_dispatch([&](const QueuedMessageMetadata& meta,const Message& message) {
    ++calls;
    REQUIRE(meta.sender.domain == r.f.sender);
    REQUIRE(meta.sender.worker == r.f.worker);
    REQUIRE(meta.target == r.f.target);
    REQUIRE(message.topic == r.message.topic);
    REQUIRE(message.body == r.message.body);
  }) == QR::delivered);
  REQUIRE(calls == 1);
  r.send(1); REQUIRE_FALSE(r.adapter.try_enqueue(r.f.target,queue));
  REQUIRE(queue.try_dispatch([](const QueuedMessageMetadata&,const Message&) {}) == QR::empty);
  r.send(2); REQUIRE(r.adapter.try_enqueue(r.f.target,queue));
  REQUIRE(queue.try_dispatch([](const QueuedMessageMetadata&,const Message&) {}) == QR::delivered);
  REQUIRE_FALSE(r.source.failed());
}
