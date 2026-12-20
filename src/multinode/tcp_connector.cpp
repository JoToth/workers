/* BSD 3-Clause License
*
* Copyright (c) 2026, Jozsef Toth
* All rights reserved.
*
* Redistribution and use in source and binary forms, with or without
* modification, are permitted provided that the following conditions are met:
*
* 1. Redistributions of source code must retain the above copyright notice,
*    this list of conditions and the following disclaimer.
*
* 2. Redistributions in binary form must reproduce the above copyright notice,
*    this list of conditions and the following disclaimer in the documentation
*    and/or other materials provided with the distribution.
*
* 3. Neither the name of the copyright holder nor the names of its
*    contributors may be used to endorse or promote products derived from
*    this software without specific prior written permission.
*
* THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
* AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
* IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
* ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE
* LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
* CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
* SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
* INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
* CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
* ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
* POSSIBILITY OF SUCH DAMAGE.
*/

#include "Workers/multinode/connectors.hpp"

#if WORKERS_ENABLE_MULTINODE && WORKERS_ENABLE_TCP

#include <Workers/Workers.hpp>
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <stop_token>
#include <thread>

#if defined(_WIN32)
  #include <winsock2.h>
  #include <ws2tcpip.h>
  static void wsa_init_once() {
    static std::once_flag once;
    std::call_once(once, [] {
      WSADATA w;
      if (WSAStartup(MAKEWORD(2,2), &w) != 0)
        throw std::runtime_error("WSAStartup failed");
    });
  }
  using sock_t = SOCKET;
  static constexpr sock_t bad_sock = INVALID_SOCKET;
  static void closesock(sock_t s) { if (s != bad_sock) closesocket(s); }
  static bool nonblocking(sock_t s) { u_long yes = 1; return ioctlsocket(s, FIONBIO, &yes) == 0; }
  static bool retry_io() { const int e = WSAGetLastError(); return e == WSAEWOULDBLOCK || e == WSAEINTR; }
  static bool connecting() { const int e = WSAGetLastError(); return e == WSAEWOULDBLOCK || e == WSAEINPROGRESS || e == WSAEINTR; }
#else
  #include <arpa/inet.h>
  #include <fcntl.h>
  #include <netdb.h>
  #include <poll.h>
  #include <sys/socket.h>
  #include <unistd.h>
  using sock_t = int;
  static constexpr sock_t bad_sock = -1;
  static void closesock(sock_t s) { if (s != bad_sock) close(s); }
  static bool nonblocking(sock_t s) {
    const int flags = fcntl(s, F_GETFL);
    return flags >= 0 && fcntl(s, F_SETFL, flags | O_NONBLOCK) == 0;
  }
  static bool retry_io() { return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR; }
  static bool connecting() { return errno == EINPROGRESS || errno == EINTR; }
#endif

namespace Workers::Multinode {
namespace {
// A descriptor is closed only when its last I/O user releases it. In particular,
// a concurrent publisher cannot accidentally send on a reused descriptor.
struct Socket {
  sock_t fd = bad_sock;
  Socket() = default;
  Socket(const Socket&) = delete;
  Socket& operator=(const Socket&) = delete;
  ~Socket() { closesock(fd); }
};

struct Session {
  std::atomic<bool> running{true};
  std::atomic<std::shared_ptr<Socket>> connected;
  std::mutex send_mutex;
};

// A finite wait is intentional: stop requests never need to close a descriptor
// from another thread. This also covers a listener before accept and a pending
// nonblocking connect. DNS resolution and application callbacks are cooperative
// limitations, not socket waits.
bool wait_ready(sock_t s, short events, const Session& state) {
  while (state.running.load()) {
#if defined(_WIN32)
    WSAPOLLFD p{s, events, 0};
    const int rc = WSAPoll(&p, 1, 25);
#else
    pollfd p{s, events, 0};
    const int rc = ::poll(&p, 1, 25);
#endif
    if (rc > 0) return state.running.load() && !(p.revents & POLLNVAL);
    if (rc < 0 && !retry_io()) return false;
  }
  return false;
}

bool send_all(sock_t s, const void* data, std::size_t n, const Session& state) {
  const char* p = static_cast<const char*>(data);
  while (n > 0 && state.running.load()) {
#if defined(_WIN32)
    const int sent = ::send(s, p, static_cast<int>(n), 0);
#else
    const auto sent = ::send(s, p, n,
#ifdef MSG_NOSIGNAL
                             MSG_NOSIGNAL
#else
                             0
#endif
    );
#endif
    if (sent < 0 && retry_io()) {
      if (wait_ready(s, POLLOUT, state)) continue;
      return false;
    }
    if (sent <= 0) return false;
    p += sent;
    n -= static_cast<std::size_t>(sent);
  }
  return n == 0;
}

bool recv_all(sock_t s, void* data, std::size_t n, const Session& state) {
  char* p = static_cast<char*>(data);
  while (n > 0 && state.running.load()) {
#if defined(_WIN32)
    const int got = ::recv(s, p, static_cast<int>(n), 0);
#else
    const auto got = ::recv(s, p, n, 0);
#endif
    if (got < 0 && retry_io()) {
      if (wait_ready(s, POLLIN, state)) continue;
      return false;
    }
    if (got <= 0) return false;
    p += got;
    n -= static_cast<std::size_t>(got);
  }
  return n == 0;
}

constexpr std::size_t max_topic_bytes = 64 * 1024;
constexpr std::size_t max_body_bytes = 16 * 1024 * 1024;

bool send_frame(sock_t s, const Queue::Message& msg, const Session& state) {
  const auto tlen = static_cast<std::uint32_t>(msg.topic.size());
  const auto blen = static_cast<std::uint32_t>(msg.body.size());
  const auto tlen_n = htonl(tlen);
  const auto blen_n = htonl(blen);
  return send_all(s, &tlen_n, sizeof(tlen_n), state) &&
         send_all(s, &blen_n, sizeof(blen_n), state) &&
         (!tlen || send_all(s, msg.topic.data(), tlen, state)) &&
         (!blen || send_all(s, msg.body.data(), blen, state));
}

bool recv_frame(sock_t s, Queue::Message& out, const Session& state) {
  std::uint32_t tlen_n = 0, blen_n = 0;
  if (!recv_all(s, &tlen_n, sizeof(tlen_n), state) ||
      !recv_all(s, &blen_n, sizeof(blen_n), state)) return false;
  const auto tlen = ntohl(tlen_n);
  const auto blen = ntohl(blen_n);
  if (tlen > max_topic_bytes || blen > max_body_bytes) return false;
  out.topic.assign(tlen, '\0');
  out.body.assign(blen, 0);
  return (!tlen || recv_all(s, out.topic.data(), tlen, state)) &&
         (!blen || recv_all(s, out.body.data(), blen, state));
}

std::shared_ptr<Socket> accept_peer(const TcpOptions& opt, const Session& state) {
  Socket listener;
  listener.fd = ::socket(AF_INET, SOCK_STREAM, 0);
  if (listener.fd == bad_sock || !nonblocking(listener.fd)) return {};
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_ANY);
  addr.sin_port = htons(opt.listen_port);
  int yes = 1;
#if defined(_WIN32)
  setsockopt(listener.fd, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&yes), sizeof(yes));
#else
  setsockopt(listener.fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
#endif
  if (::bind(listener.fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0)
    return {}; // TCP_FAULT_AUDIT bind
  if (::listen(listener.fd, 1) != 0)
    return {}; // TCP_FAULT_AUDIT listen
  auto peer = std::make_shared<Socket>();
  while (state.running.load()) {
    peer->fd = ::accept(listener.fd, nullptr, nullptr);
    if (peer->fd != bad_sock) return nonblocking(peer->fd) ? peer : nullptr;
    if (!retry_io()) return {}; // TCP_FAULT_AUDIT accept
    if (!wait_ready(listener.fd, POLLIN, state)) break;
  }
  return {};
}

std::shared_ptr<Socket> connect_peer(const TcpOptions& opt, const Session& state) {
  addrinfo hints{};
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_STREAM;
  addrinfo* res = nullptr;
  const auto port = std::to_string(opt.connect_port);
  if (::getaddrinfo(opt.connect_host.c_str(), port.c_str(), &hints, &res) != 0) return {};
  std::unique_ptr<addrinfo, decltype(&::freeaddrinfo)> addresses(res, ::freeaddrinfo);
  if (!state.running.load() || !res) return {};
  auto peer = std::make_shared<Socket>();
  peer->fd = ::socket(res->ai_family, res->ai_socktype, res->ai_protocol);
  if (peer->fd == bad_sock || !nonblocking(peer->fd)) return {};
  if (::connect(peer->fd, res->ai_addr, static_cast<int>(res->ai_addrlen)) != 0) {
    if (!connecting()) return {}; // TCP_FAULT_AUDIT connect
    if (!wait_ready(peer->fd, POLLOUT, state)) return {};
    int error = 0;
#if defined(_WIN32)
    int len = sizeof(error);
    if (::getsockopt(peer->fd, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &len) != 0 || error) return {};
#else
    socklen_t len = sizeof(error);
    if (::getsockopt(peer->fd, SOL_SOCKET, SO_ERROR, &error, &len) != 0 || error) return {};
#endif
  }
  return peer;
}

void io_main(const TcpOptions& opt, const std::shared_ptr<Session>& state,
             const MessageHandler& handler, std::stop_token token) {
  std::stop_callback cancel(token, [&] { state->running.store(false); });
  struct Cleanup {
    Session& state;
    ~Cleanup() { state.running.store(false); state.connected.store(nullptr); }
  } cleanup{*state};
  if (!state->running.load()) return;
  auto peer = opt.listen_port ? accept_peer(opt, *state) : connect_peer(opt, *state);
  if (!peer || !state->running.load()) return;
  state->connected.store(peer);
  while (state->running.load()) {
    Queue::Message msg;
    if (!recv_frame(peer->fd, msg, *state)) break;
    if (state->running.load() && handler) handler(msg);
  }
}
} // namespace

class TcpConnector final : public Connector {
public:
  explicit TcpConnector(TcpOptions opt, std::optional<ThreadOptions> thread = {},
                        std::optional<PoolHandle> pool = {})
      : opt_(std::move(opt)), options_(std::move(thread)), pool_(std::move(pool)) {}
  ~TcpConnector() override { try { stop(); } catch (...) {} }

  void start(MessageHandler on_msg) override {
#if defined(_WIN32)
    wsa_init_once();
#endif
    if (io_.joinable() || managed_) stop();
    auto state = std::make_shared<Session>();
    auto body = [opt = opt_, state, handler = std::move(on_msg)](std::stop_token token) {
      io_main(opt, state, handler, token);
    };
    session_.store(state);
    try {
      if (options_) {
        auto thread = pool_ ? pool_->create_thread(*options_, std::move(body))
                            : Workers::create_thread(*options_, std::move(body));
        if (!thread) throw std::runtime_error("TCP managed I/O thread startup failed");
        managed_.emplace(std::move(thread));
      } else {
        io_ = std::jthread([body = std::move(body)](std::stop_token token) {
          try { body(token); } catch (...) { /* End the failed unmanaged session. */ }
        });
      }
    } catch (...) {
      state->running.store(false);
      session_.store(nullptr);
      throw;
    }
  }

  void stop() override {
    if (auto state = session_.load()) state->running.store(false);
    if (io_.joinable()) {
      io_.request_stop();
      if (io_.get_id() == std::this_thread::get_id())
        throw std::runtime_error("TCP connector cannot join its own I/O thread");
      io_.join();
    }
    if (managed_) {
      auto status = managed_->stop();
      if (status) status = managed_->remove();
      if (!status && status.code != ErrorCode::stale_handle)
        throw std::runtime_error("TCP managed I/O thread cleanup pending");
      managed_.reset();
    }
    session_.store(nullptr);
  }

  void publish(Queue::Message msg) override {
    if (msg.topic.size() > max_topic_bytes || msg.body.size() > max_body_bytes) return;
    auto state = session_.load();
    if (!state || !state->running.load()) return;
    std::lock_guard lock(state->send_mutex);
    auto peer = state->connected.load();
    if (peer && state->running.load() && !send_frame(peer->fd, msg, *state))
      state->running.store(false); // A partially sent frame cannot be resumed by another publish.
  }

  std::string id() const override { return opt_.id; }
private:
  TcpOptions opt_;
  std::optional<ThreadOptions> options_;
  std::optional<PoolHandle> pool_;
  std::optional<ThreadHandle> managed_;
  std::atomic<std::shared_ptr<Session>> session_;
  std::jthread io_;
};

static bool valid_tcp(const TcpOptions& opt) {
  if (opt.id.empty()) return false;
  const bool server = opt.listen_port != 0;
  const bool client = !opt.connect_host.empty() && opt.connect_port != 0;
  return server != client;
}

ConnectorPtr make_tcp(const TcpOptions& opt) noexcept {
  if (!valid_tcp(opt)) return nullptr;
  try { return std::make_unique<TcpConnector>(opt); }
  catch (...) { return nullptr; } // TCP_FAULT_AUDIT factory
}
ConnectorPtr make_tcp(const TcpOptions& opt, const ThreadOptions& thread) noexcept {
  if (!valid_tcp(opt)) return nullptr;
  try { return std::make_unique<TcpConnector>(opt, thread); }
  catch (...) { return nullptr; }
}
ConnectorPtr make_tcp(const TcpOptions& opt, const ThreadOptions& thread, const PoolHandle& pool) noexcept {
  if (!valid_tcp(opt)) return nullptr;
  try { return std::make_unique<TcpConnector>(opt, thread, pool); }
  catch (...) { return nullptr; }
}

} // namespace Workers::Multinode
#endif
