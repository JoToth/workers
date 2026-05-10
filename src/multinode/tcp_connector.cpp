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

#include <atomic>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <thread>

#if defined(_WIN32)
  #include <winsock2.h>
  #include <ws2tcpip.h>
  static std::atomic<bool> g_wsa_inited{false};
  static void wsa_init_once() {
    bool expected = false;
    if (!g_wsa_inited.compare_exchange_strong(expected, true)) return;
    WSADATA w;
    if (WSAStartup(MAKEWORD(2,2), &w) != 0) {
      g_wsa_inited.store(false);
      throw std::runtime_error("WSAStartup failed");
    }
  }
  using sock_t = SOCKET;
  static constexpr sock_t bad_sock = INVALID_SOCKET;
  static void closesock(sock_t s) { if (s != bad_sock) closesocket(s); }
#else
  #include <arpa/inet.h>
  #include <netdb.h>
  #include <sys/socket.h>
  #include <unistd.h>
  using sock_t = int;
  static constexpr sock_t bad_sock = -1;
  static void closesock(sock_t s) { if (s != bad_sock) close(s); }
#endif

namespace Workers::Multinode {

static bool send_all(sock_t s, const void* data, std::size_t n) {
  const char* p = static_cast<const char*>(data);
  while (n > 0) {
#if defined(_WIN32)
    int sent = ::send(s, p, static_cast<int>(n), 0);
#else
    ssize_t sent = ::send(s, p, n, 0);
#endif
    if (sent <= 0) return false;
    p += sent;
    n -= static_cast<std::size_t>(sent);
  }
  return true;
}

static bool recv_all(sock_t s, void* data, std::size_t n) {
  char* p = static_cast<char*>(data);
  while (n > 0) {
#if defined(_WIN32)
    int got = ::recv(s, p, static_cast<int>(n), 0);
#else
    ssize_t got = ::recv(s, p, n, 0);
#endif
    if (got <= 0) return false;
    p += got;
    n -= static_cast<std::size_t>(got);
  }
  return true;
}

class TcpConnector final : public Connector {
public:
  explicit TcpConnector(TcpOptions opt) : opt_(std::move(opt)) {}

  void start(MessageHandler on_msg) override {
#if defined(_WIN32)
    wsa_init_once();
#endif
    handler_ = std::move(on_msg);
    running_.store(true, std::memory_order_release);
    io_ = std::thread([this] { io_thread_main(); });
  }

  void stop() override {
    running_.store(false, std::memory_order_release);

    // Best-effort: closing socket wakes recv.
    closesock(sock_);
    closesock(listen_sock_);
    sock_ = bad_sock;
    listen_sock_ = bad_sock;

    if (io_.joinable()) io_.join();
  }

  void publish(Queue::Message msg) override {
    (void)send_frame(msg);
  }

  std::string id() const override { return opt_.id; }

private:
  bool send_frame(const Queue::Message& msg) {
    auto s = sock_;
    if (s == bad_sock) return false;

    std::uint32_t tlen = static_cast<std::uint32_t>(msg.topic.size());
    std::uint32_t blen = static_cast<std::uint32_t>(msg.body.size());
    std::uint32_t tlen_n = htonl(tlen);
    std::uint32_t blen_n = htonl(blen);

    if (!send_all(s, &tlen_n, sizeof(tlen_n))) return false;
    if (!send_all(s, &blen_n, sizeof(blen_n))) return false;
    if (tlen && !send_all(s, msg.topic.data(), tlen)) return false;
    if (blen && !send_all(s, msg.body.data(), blen)) return false;
    return true;
  }

  bool recv_frame(Queue::Message& out) {
    auto s = sock_;
    if (s == bad_sock) return false;

    std::uint32_t tlen_n = 0, blen_n = 0;
    if (!recv_all(s, &tlen_n, sizeof(tlen_n))) return false;
    if (!recv_all(s, &blen_n, sizeof(blen_n))) return false;

    std::uint32_t tlen = ntohl(tlen_n);
    std::uint32_t blen = ntohl(blen_n);

    out.topic.assign(tlen, '\0');
    out.body.assign(blen, 0);

    if (tlen && !recv_all(s, out.topic.data(), tlen)) return false;
    if (blen && !recv_all(s, out.body.data(), blen)) return false;
    return true;
  }

  void io_thread_main() {
    sock_t s = bad_sock;

    if (opt_.listen_port != 0) {
      listen_sock_ = ::socket(AF_INET, SOCK_STREAM, 0);
      if (listen_sock_ == bad_sock) return;

      sockaddr_in addr{};
      addr.sin_family = AF_INET;
      addr.sin_addr.s_addr = htonl(INADDR_ANY);
      addr.sin_port = htons(opt_.listen_port);

      int yes = 1;
#if defined(_WIN32)
      setsockopt(listen_sock_, SOL_SOCKET, SO_REUSEADDR, (const char*)&yes, sizeof(yes));
#else
      setsockopt(listen_sock_, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
#endif

      if (::bind(listen_sock_, (sockaddr*)&addr, sizeof(addr)) != 0) return;
      if (::listen(listen_sock_, 1) != 0) return;

      sockaddr_in caddr{};
#if defined(_WIN32)
      int clen = sizeof(caddr);
#else
      socklen_t clen = sizeof(caddr);
#endif
      s = ::accept(listen_sock_, (sockaddr*)&caddr, &clen);
    } else {
      // client connect
      addrinfo hints{};
      hints.ai_family = AF_INET;
      hints.ai_socktype = SOCK_STREAM;

      addrinfo* res = nullptr;
      const std::string port_str = std::to_string(opt_.connect_port);
      if (::getaddrinfo(opt_.connect_host.c_str(), port_str.c_str(), &hints, &res) != 0) return;

      s = ::socket(res->ai_family, res->ai_socktype, res->ai_protocol);
      if (s != bad_sock) {
        if (::connect(s, res->ai_addr, (int)res->ai_addrlen) != 0) {
          closesock(s);
          s = bad_sock;
        }
      }
      ::freeaddrinfo(res);
    }

    sock_ = s;
    if (s == bad_sock) return;

    while (running_.load(std::memory_order_acquire)) {
      Queue::Message m;
      if (!recv_frame(m)) break;
      if (handler_) handler_(m);
    }

    closesock(s);
    sock_ = bad_sock;
  }

  TcpOptions opt_;
  std::atomic<bool> running_{false};
  MessageHandler handler_;
  std::thread io_;

  sock_t sock_ = bad_sock;
  sock_t listen_sock_ = bad_sock;
};

ConnectorPtr make_tcp(const TcpOptions& opt) noexcept {
  // Basic validation
  if (opt.id.empty()) return nullptr;
  const bool server = (opt.listen_port != 0);
  const bool client = (!opt.connect_host.empty() && opt.connect_port != 0);
  if (server == client) return nullptr; // exactly one mode

  try {
    return std::make_unique<TcpConnector>(opt);
  } catch (...) {
    return nullptr;
  }
}

} // namespace Workers::Multinode

#endif
