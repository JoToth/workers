#include <Workers/runtime/tls_authenticated_channel.hpp>

#include <openssl/pem.h>
#include <openssl/err.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <unistd.h>
#include <signal.h>
#include <pthread.h>
#include <cerrno>
#include <climits>
#include <algorithm>
#include <openssl/rand.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>
#include <array>
#include <string_view>
#include <utility>
#include <stdexcept>

namespace Workers::runtime {
namespace {
using Context = std::unique_ptr<SSL_CTX, decltype(&SSL_CTX_free)>;
using Ssl = std::unique_ptr<SSL, decltype(&SSL_free)>;
using Bio = std::unique_ptr<BIO, decltype(&BIO_free)>;
using Cert = std::unique_ptr<X509, decltype(&X509_free)>;
using Crl = std::unique_ptr<X509_CRL, decltype(&X509_CRL_free)>;
using Names = std::unique_ptr<GENERAL_NAMES, decltype(&GENERAL_NAMES_free)>;

bool exact_dns_san(X509* peer, std::string_view expected) {
  // Match the configured principal as bytes, not as a hostname pattern.
  if (expected.find('*') != std::string_view::npos || expected.find('\0') != std::string_view::npos) return false;
  Names names(static_cast<GENERAL_NAMES*>(X509_get_ext_d2i(peer, NID_subject_alt_name, nullptr, nullptr)),
              GENERAL_NAMES_free);
  if (!names) return false;
  for (int i = 0; i < sk_GENERAL_NAME_num(names.get()); ++i) {
    const auto* name = sk_GENERAL_NAME_value(names.get(), i);
    if (!name || name->type != GEN_DNS) continue;
    const auto* dns = name->d.dNSName;
    if (!dns || ASN1_STRING_length(dns) <= 0) continue;
    const std::string_view actual(reinterpret_cast<const char*>(ASN1_STRING_get0_data(dns)),
                                  static_cast<std::size_t>(ASN1_STRING_length(dns)));
    if (actual == expected) return true;
  }
  return false;
}

std::string hex(const std::array<unsigned char, 32>& data) {
  constexpr char digits[] = "0123456789abcdef";
  std::array<char, 64> result{};
  for (std::size_t i = 0; i < data.size(); ++i) {
    result[2 * i] = digits[data[i] >> 4];
    result[2 * i + 1] = digits[data[i] & 15];
  }
  return std::string(result.data(), result.size());
}
// Only this duplicate is owned. The original descriptor remains with the host.
// shutdown retires the shared stream even when the host still has a reference.
struct OwnedSocket {
  int fd;
  bool started = false;
  explicit OwnedSocket(int original) noexcept : fd(::fcntl(original, F_DUPFD_CLOEXEC, 0)) {}
  OwnedSocket(OwnedSocket&& other) noexcept
      : fd(std::exchange(other.fd, -1)), started(other.started) {}
  OwnedSocket(const OwnedSocket&) = delete;
  ~OwnedSocket() { retire(); }
  void retire() noexcept {
    if (fd < 0) return;
    if (started) (void)::shutdown(fd, SHUT_RDWR);
    (void)::close(std::exchange(fd, -1)); // Linux: never retry close after EINTR.
  }
  bool connected_tcp() const noexcept {
    sockaddr_storage peer{};
    socklen_t size = sizeof(peer);
    int protocol = 0;
    socklen_t protocol_size = sizeof(protocol);
    return fd >= 0 && ::getpeername(fd, reinterpret_cast<sockaddr*>(&peer), &size) == 0 &&
        (peer.ss_family == AF_INET || peer.ss_family == AF_INET6) &&
        ::getsockopt(fd, SOL_SOCKET, SO_PROTOCOL, &protocol, &protocol_size) == 0 &&
        protocol == IPPROTO_TCP;
  }
};
// OpenSSL's socket BIO can generate SIGPIPE on reads as well as writes (TLS
// alerts). Block it only in the calling thread, retain any prior pending
// signal, and drain a newly generated signal before restoring the mask.
class SigpipeGuard {
 public:
  SigpipeGuard() noexcept {
    if (::sigemptyset(&set_) != 0 || ::sigaddset(&set_, SIGPIPE) != 0 ||
        ::pthread_sigmask(SIG_BLOCK, &set_, &old_) != 0) return;
    masked_ = true;
    sigset_t pending{};
    if (::sigpending(&pending) == 0) {
      const int present = ::sigismember(&pending, SIGPIPE);
      ready_ = present >= 0;
      previously_pending_ = present == 1;
    }
  }
  SigpipeGuard(const SigpipeGuard&) = delete;
  ~SigpipeGuard() {
    if (!masked_) return;
    if (ready_ && !previously_pending_) {
      const timespec zero{};
      while (::sigtimedwait(&set_, nullptr, &zero) < 0 && errno == EINTR) {}
    }
    (void)::pthread_sigmask(SIG_SETMASK, &old_, nullptr);
  }
  bool ready() const noexcept { return ready_; }
 private:
  sigset_t set_{}, old_{};
  bool masked_ = false, ready_ = false, previously_pending_ = false;
};
using IoClock = std::chrono::steady_clock;
struct IoBudget {
  IoClock::time_point started;
  std::chrono::milliseconds timeout;
  std::chrono::milliseconds remaining() const noexcept {
    // Subtract elapsed time rather than adding a potentially huge host budget
    // to the clock: no overflow converting milliseconds to clock ticks.
    if (timeout.count() == 0) return std::chrono::milliseconds::max();
    return timeout - std::chrono::duration_cast<std::chrono::milliseconds>(IoClock::now() - started);
  }
};
bool wait_for_io(SSL* ssl, int error, const IoBudget& budget) {
  if (error != SSL_ERROR_WANT_READ && error != SSL_ERROR_WANT_WRITE) return false;
  pollfd descriptor{SSL_get_fd(ssl), static_cast<short>(error == SSL_ERROR_WANT_READ ? POLLIN : POLLOUT), 0};
  for (;;) {
    const auto left = budget.remaining();
    if (left.count() <= 0) return false;
    const auto wait_ms = static_cast<int>(std::min(left, std::chrono::milliseconds{INT_MAX}).count());
    const int ready = ::poll(&descriptor, 1, wait_ms);
    if (ready > 0) return true; // OpenSSL interprets EOF and socket errors.
    if (ready < 0 && errno != EINTR) return false;
    // Timeout (including an INT_MAX-sized wait) or interrupted poll: recompute.
  }
}
} // namespace

struct TlsAuthenticatedChannel::Impl {
  OwnedSocket socket;
  Ssl ssl;
  MultinodeSessionIdentity identity;
  std::chrono::milliseconds frame_timeout;
  bool failed = false;
};

TlsAuthenticatedChannel::TlsAuthenticatedChannel(std::unique_ptr<Impl> impl) noexcept
    : impl_(std::move(impl)) {}
TlsAuthenticatedChannel::~TlsAuthenticatedChannel() = default;
const MultinodeSessionIdentity& TlsAuthenticatedChannel::identity() const noexcept {
  return impl_->identity;
}

std::unique_ptr<TlsAuthenticatedChannel> TlsAuthenticatedChannel::authenticate(
    int fd, TlsChannelRole role, const TlsChannelOptions& options) {
  const auto& limits = options.timeout.transport;
  const auto frame_timeout = Workers::detail::timeout_milliseconds(limits.frame, options.frame_timeout);
  const auto handshake_timeout = Workers::detail::timeout_milliseconds(limits.handshake, options.handshake_timeout);
  if (fd < 0 || options.expected_peer.empty() || options.timeout.process.specified() || options.timeout.thread.task.specified() ||
      (limits.frame.specified() ? frame_timeout.count() < 0 : frame_timeout.count() <= 0) ||
      (limits.handshake.specified() ? handshake_timeout.count() < 0 : handshake_timeout.count() <= 0)) return nullptr;
  if (role != TlsChannelRole::client && role != TlsChannelRole::server) return nullptr;
  // OpenSSL file entry points accept C strings, not length-aware paths.
  if (options.trust_anchor_pem.find('\0') != std::string::npos ||
      options.certificate_chain_pem.find('\0') != std::string::npos ||
      options.private_key_pem.find('\0') != std::string::npos ||
      options.crl_pem.find('\0') != std::string::npos) return nullptr;
  Context ctx(SSL_CTX_new(TLS_method()), SSL_CTX_free);
  if (!ctx || SSL_CTX_set_min_proto_version(ctx.get(), TLS1_3_VERSION) != 1 ||
      SSL_CTX_set_max_proto_version(ctx.get(), TLS1_3_VERSION) != 1) return nullptr;
  SSL_CTX_set_verify(ctx.get(), SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT, nullptr);
  SSL_CTX_set_session_cache_mode(ctx.get(), SSL_SESS_CACHE_OFF);
  SSL_CTX_set_options(ctx.get(), SSL_OP_NO_TICKET);
  if (SSL_CTX_set_num_tickets(ctx.get(), 0) != 1 ||
      SSL_CTX_set_max_early_data(ctx.get(), 0) != 1) return nullptr;
  // Encrypted keys are not supported by this synchronous file API; never prompt.
  SSL_CTX_set_default_passwd_cb(ctx.get(), [](char*, int, int, void*) { return 0; });
  Bio anchor_file(BIO_new_file(options.trust_anchor_pem.c_str(), "r"), BIO_free);
  if (!anchor_file) return nullptr;
  Cert anchor(PEM_read_bio_X509(anchor_file.get(), nullptr, nullptr, nullptr), X509_free);
  auto* store = SSL_CTX_get_cert_store(ctx.get());
  if (!anchor || X509_check_ca(anchor.get()) <= 0 || X509_STORE_add_cert(store, anchor.get()) != 1) return nullptr;
  if (!options.crl_pem.empty()) {
    Bio crl_file(BIO_new_file(options.crl_pem.c_str(), "r"), BIO_free);
    if (!crl_file) return nullptr;
    Crl crl(PEM_read_bio_X509_CRL(crl_file.get(), nullptr, nullptr, nullptr), X509_CRL_free);
    if (!crl || X509_STORE_add_crl(store, crl.get()) != 1 ||
        X509_STORE_set_flags(store, X509_V_FLAG_CRL_CHECK | X509_V_FLAG_CRL_CHECK_ALL) != 1) return nullptr;
  }
  if (SSL_CTX_use_certificate_chain_file(ctx.get(), options.certificate_chain_pem.c_str()) != 1 ||
      SSL_CTX_use_PrivateKey_file(ctx.get(), options.private_key_pem.c_str(), SSL_FILETYPE_PEM) != 1 ||
      SSL_CTX_check_private_key(ctx.get()) != 1) return nullptr;
  OwnedSocket socket(fd);
  if (!socket.connected_tcp()) return nullptr;
  Ssl ssl(SSL_new(ctx.get()), SSL_free);
  if (!ssl || SSL_set_fd(ssl.get(), socket.fd) != 1) return nullptr;
  SigpipeGuard signals;
  if (!signals.ready()) return nullptr;
  // Never block inside OpenSSL beyond the independent handshake I/O budget.
  const int flags = ::fcntl(socket.fd, F_GETFL);
  if (flags < 0 || ::fcntl(socket.fd, F_SETFL, flags | O_NONBLOCK) < 0) return nullptr;
  socket.started = true;
  const IoBudget budget{IoClock::now(), handshake_timeout};
  for (;;) {
    if (budget.remaining().count() <= 0) return nullptr;
    ERR_clear_error();
    const int status = role == TlsChannelRole::server ? SSL_accept(ssl.get()) : SSL_connect(ssl.get());
    if (status == 1) break;
    if (!wait_for_io(ssl.get(), SSL_get_error(ssl.get(), status), budget)) return nullptr;
  }
  if (budget.remaining().count() <= 0 || SSL_get_verify_result(ssl.get()) != X509_V_OK) return nullptr;
  Cert peer(SSL_get1_peer_certificate(ssl.get()), X509_free);
  if (!peer || !exact_dns_san(peer.get(), options.expected_peer)) return nullptr;
  std::array<unsigned char, 32> fingerprint{}, incarnation{};
  unsigned int fingerprint_size = 0;
  if (X509_digest(anchor.get(), EVP_sha256(), fingerprint.data(), &fingerprint_size) != 1 ||
      fingerprint_size != fingerprint.size() || RAND_bytes(incarnation.data(), incarnation.size()) != 1) return nullptr;
  auto impl = std::make_unique<Impl>(Impl{std::move(socket), std::move(ssl),
      {hex(fingerprint), options.expected_peer,
       hex(incarnation)}, frame_timeout});
  return std::unique_ptr<TlsAuthenticatedChannel>(new TlsAuthenticatedChannel(std::move(impl)));
}

namespace {
constexpr std::size_t frame_header_size = 24;
constexpr std::size_t max_frame_payload = 128 * 1024;
void put_be(std::span<std::uint8_t> bytes, std::uint64_t value) {
  for (auto it = bytes.rbegin(); it != bytes.rend(); ++it) {
    *it = static_cast<std::uint8_t>(value & 0xff);
    value >>= 8;
  }
}
std::uint64_t get_be(std::span<const std::uint8_t> bytes) {
  std::uint64_t value = 0;
  for (auto byte : bytes) value = (value << 8) | byte;
  return value;
}
}
namespace {
template<class Byte, class Operation>
bool transfer_exact(SSL* ssl, std::span<Byte> bytes, const IoBudget& budget, Operation operation) {
  SigpipeGuard signals;
  if (!signals.ready()) return false;
  while (!bytes.empty()) {
    if (budget.remaining().count() <= 0) return false;
    std::size_t count = 0;
    // SSL_get_error requires an empty thread-local error queue before I/O,
    // and must be called immediately after the failed operation.
    ERR_clear_error();
    const int status = operation(ssl, bytes.data(), bytes.size(), &count);
    if (status != 1) {
      if (!wait_for_io(ssl, SSL_get_error(ssl, status), budget)) return false;
      continue; // Retry the identical buffer/length after WANT_READ/WRITE.
    }
    if (count == 0) return false;
    bytes = bytes.subspan(count);
  }
  return budget.remaining().count() > 0;
}
} // namespace
bool TlsAuthenticatedChannel::failed() const noexcept { return impl_->failed; }
void TlsAuthenticatedChannel::invalidate() noexcept {
  impl_->failed = true;
  impl_->ssl.reset();
  impl_->socket.retire();
}
bool TlsAuthenticatedChannel::read_exact(std::span<std::uint8_t> bytes, IoClock::time_point started) {
  if (failed()) return false;
  if (!transfer_exact(impl_->ssl.get(), bytes, {started, impl_->frame_timeout}, SSL_read_ex)) {
    invalidate();
    return false;
  }
  return true;
}
bool TlsAuthenticatedChannel::write_exact(std::span<const std::uint8_t> bytes, IoClock::time_point started) {
  if (failed()) return false;
  if (!transfer_exact(impl_->ssl.get(), bytes, {started, impl_->frame_timeout}, SSL_write_ex)) {
    invalidate();
    return false;
  }
  return true;
}
bool TlsAuthenticatedChannel::send(std::uint64_t sequence, std::uint32_t target_code,
                                    const Queue::Message& message) {
  if (sequence == 0 || message.topic.size() > max_frame_payload ||
      message.body.size() > max_frame_payload - message.topic.size()) return false;
  std::array<std::uint8_t, frame_header_size> header{};
  std::span<std::uint8_t> bytes(header);
  put_be(bytes.subspan(0, 4), 1);
  put_be(bytes.subspan(4, 8), sequence);
  put_be(bytes.subspan(12, 4), target_code);
  put_be(bytes.subspan(16, 4), message.topic.size());
  put_be(bytes.subspan(20, 4), message.body.size());
  const auto started = IoClock::now();
  return write_exact(header, started) &&
      write_exact({reinterpret_cast<const std::uint8_t*>(message.topic.data()), message.topic.size()}, started) &&
      write_exact(message.body, started);
}
TlsSessionSource::TlsSessionSource(std::unique_ptr<TlsAuthenticatedChannel> channel,
    MessageIdentity sender, std::uint32_t target_code, DomainHandle target,
    MultinodeReplayLimits limits)
    : MultinodeSessionSource(limits), channel_(std::move(channel)), sender_(sender),
      target_code_(target_code), target_(target) {
  if (!channel_) throw std::invalid_argument("TLS source requires authenticated channel");
}
bool TlsSessionSource::failed() const noexcept { return channel_->failed(); }
const MultinodeSessionIdentity& TlsSessionSource::identity() const noexcept { return channel_->identity(); }
std::optional<MultinodeReceivedMessage> TlsSessionSource::receive() {
  // Once reception starts, every incomplete frame (including an exception
  // during allocation or evidence construction) poisons the byte stream.
  struct ReceiveGuard {
    TlsAuthenticatedChannel& channel;
    bool complete = false;
    ~ReceiveGuard() { if (!complete) channel.invalidate(); }
  } guard{*channel_};
  const auto started = IoClock::now();
  std::array<std::uint8_t, frame_header_size> raw{};
  if (!channel_->read_exact(raw, started)) return std::nullopt;
  const std::span<const std::uint8_t> bytes(raw);
  const auto version = static_cast<std::uint32_t>(get_be(bytes.subspan(0, 4)));
  const auto sequence = get_be(bytes.subspan(4, 8));
  const auto target_code = static_cast<std::uint32_t>(get_be(bytes.subspan(12, 4)));
  const auto topic_size = static_cast<std::size_t>(get_be(bytes.subspan(16, 4)));
  const auto body_size = static_cast<std::size_t>(get_be(bytes.subspan(20, 4)));
  if (version != 1 || sequence == 0 || target_code != target_code_ ||
      topic_size > max_frame_payload || body_size > max_frame_payload - topic_size) {
    return std::nullopt;
  }
  Queue::Message message;
  message.topic.resize(topic_size);
  message.body.resize(body_size);
  if (!channel_->read_exact({reinterpret_cast<std::uint8_t*>(message.topic.data()), topic_size}, started) ||
      !channel_->read_exact(message.body, started)) return std::nullopt;
  const MultinodeEnvelopeHeader header{version, sequence, sender_, target_};
  const auto& session = identity();
  // TLS-authenticated bytes and host mapping are the evidence, not caller metadata.
  std::optional<MultinodeReceivedMessage> record{MultinodeReceivedMessage{session, message, header,
      MultinodeVerifiedEnvelope{session, header, message}}};
  guard.complete = true;
  return record;
}
} // namespace Workers::runtime
