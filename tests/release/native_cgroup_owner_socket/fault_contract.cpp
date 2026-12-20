// Test-only, thread-local fault injection for local Unix socket error paths.
// Never linked into Workers, never changes cgroup state or accepts a remote peer.
#include <Workers/runtime/native_cgroup_owner_socket.hpp>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <dlfcn.h>
#include <iostream>
#include <memory>
#include <poll.h>
#include <stdexcept>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>

namespace {
using namespace Workers::runtime;
using namespace std::chrono_literals;
using S = OwnerLaunchStatus;
enum class Point { none, peer_option, credential_option, poll_error, poll_invalid,
  poll_hangup, poll_interrupt, poll_deadline, send_interrupt, send_again,
  send_short, receive_interrupt, receive_again, receive_error, unexpected_control };
struct Fault { Point point = Point::none; unsigned hits = 0; };
thread_local Fault fault;
struct Armed {
  explicit Armed(Point p) { if (fault.point != Point::none) std::abort(); fault = {p, 0}; }
  ~Armed() { fault = {}; }
  unsigned hits() const { return fault.hits; }
};
bool hit(Point p) noexcept {
  if (fault.point != p || fault.hits != 0) return false;
  ++fault.hits; return true;
}
template<class T> T next(const char* name) {
  const auto p = reinterpret_cast<T>(::dlsym(RTLD_NEXT, name));
  if (!p) std::abort();
  return p;
}
int fail(int error) { errno = error; return -1; }
void require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
struct Pair {
  int fd[2];
  Pair() { require(::socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, fd) == 0, "socketpair"); }
  ~Pair() { ::close(fd[0]); ::close(fd[1]); }
};
OwnerSocketPeer self() { return {::getpid(), ::geteuid(), ::getegid()}; }
bool equal(OwnerLaunchResult r, S status, int error) { return r.status == status && r.error == error; }
void no_request(int fd) { pollfd p{fd, POLLIN, 0}; require(::poll(&p, 1, 0) == 0, "unexpected request"); }
constexpr std::array<unsigned char, 5> request{'W','O','L','1',1};
constexpr std::array<unsigned char, 9> response{'W','O','L','1',0,0,0,0,0};
void setup_failure(Point point) {
  Pair p;
  std::unique_ptr<OwnerLaunchAdapter> a;
  unsigned hits = 0;
  { Armed arm(point); a = std::make_unique<NativeCgroupOwnerSocket>(p.fd[0], self(), 1s); hits = arm.hits(); }
  require(hits == 1 && equal(a->request_launch(), S::denied, EIO), "setup failure");
  require(equal(a->request_launch(), S::denied, EALREADY), "setup one shot");
  no_request(p.fd[1]);
}
void before_send(Point point, S status, int error) {
  Pair p;
  NativeCgroupOwnerSocket a(p.fd[0], self(), point == Point::poll_deadline ? 200ms : 1s);
  OwnerLaunchResult r{}; unsigned hits = 0;
  { Armed arm(point); r = a.request_launch(); hits = arm.hits(); }
  require(hits == 1 && equal(r, status, error), "pre-send classification");
  require(equal(a.request_launch(), S::denied, EALREADY), "pre-send one shot");
  no_request(p.fd[1]);
}
void with_reply(Point point, S status, int error) {
  Pair p;
  NativeCgroupOwnerSocket a(p.fd[0], self(), 2s);
  bool sent = false;
  std::thread owner([&] {
    pollfd ready{p.fd[1], POLLIN, 0};
    if (::poll(&ready, 1, 1000) != 1) return;
    std::array<unsigned char, 5> actual{};
    if (::recv(p.fd[1], actual.data(), actual.size(), 0) != 5 || actual != request) return;
    sent = ::send(p.fd[1], response.data(), response.size(), MSG_NOSIGNAL) == 9;
  });
  OwnerLaunchResult r{}; unsigned hits = 0;
  { Armed arm(point); r = a.request_launch(); hits = arm.hits(); }
  owner.join();
  require(sent && hits == 1 && equal(r, status, error), "reply classification");
  require(equal(a.request_launch(), S::denied, EALREADY), "reply one shot");
  no_request(p.fd[1]);
}
}

extern "C" int getsockopt(int fd, int level, int name, void* value, socklen_t* len) noexcept {
  using Fn = int(*)(int,int,int,void*,socklen_t*);
  if (level == SOL_SOCKET && name == SO_PEERCRED && hit(Point::peer_option)) return fail(EIO);
  static const auto real = next<Fn>("getsockopt"); return real(fd,level,name,value,len);
}
extern "C" int setsockopt(int fd, int level, int name, const void* value, socklen_t len) noexcept {
  using Fn = int(*)(int,int,int,const void*,socklen_t);
  if (level == SOL_SOCKET && name == SO_PASSCRED && hit(Point::credential_option)) return fail(EIO);
  static const auto real = next<Fn>("setsockopt"); return real(fd,level,name,value,len);
}
extern "C" int poll(pollfd* fds, nfds_t count, int timeout) {
  using Fn = int(*)(pollfd*,nfds_t,int);
  if (count == 1 && timeout > 0) {
    if (hit(Point::poll_error)) return fail(EIO);
    if (hit(Point::poll_invalid)) { fds[0].revents = POLLNVAL; return 1; }
    if (hit(Point::poll_hangup)) { fds[0].revents = POLLHUP; return 1; }
    if (hit(Point::poll_interrupt)) return fail(EINTR);
    if (hit(Point::poll_deadline)) { std::this_thread::sleep_for(250ms); return fail(EINTR); }
  }
  static const auto real = next<Fn>("poll"); return real(fds,count,timeout);
}
extern "C" ssize_t send(int fd, const void* data, size_t size, int flags) {
  using Fn = ssize_t(*)(int,const void*,size_t,int);
  if (size == request.size() && flags == (MSG_DONTWAIT | MSG_NOSIGNAL)) {
    if (hit(Point::send_interrupt)) return fail(EINTR);
    if (hit(Point::send_again)) return fail(EAGAIN);
    if (hit(Point::send_short)) return 1; // Synthetic inconsistent syscall result; no bytes sent.
  }
  static const auto real = next<Fn>("send"); return real(fd,data,size,flags);
}
extern "C" ssize_t recvmsg(int fd, msghdr* msg, int flags) {
  using Fn = ssize_t(*)(int,msghdr*,int);
  const bool target = flags == (MSG_DONTWAIT | MSG_TRUNC | MSG_CMSG_CLOEXEC);
  if (target) {
    if (hit(Point::receive_interrupt)) return fail(EINTR);
    if (hit(Point::receive_again)) return fail(EAGAIN);
    if (hit(Point::receive_error)) return fail(EIO);
  }
  static const auto real = next<Fn>("recvmsg");
  const auto result = real(fd,msg,flags);
  if (target && result >= 0 && hit(Point::unexpected_control)) {
    // Negative-only synthetic observation: an actual local credential record
    // is made unrecognizable to the parser, never changed to valid credentials.
    auto* c = CMSG_FIRSTHDR(msg);
    if (!c || c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_CREDENTIALS) std::abort();
    c->cmsg_type = -1;
  }
  return result;
}

int main() try {
  setup_failure(Point::peer_option);
  setup_failure(Point::credential_option);
  std::cout << "PASS: owner socket setup faults 2/2\n";
  before_send(Point::poll_error, S::failed, EIO);
  before_send(Point::poll_invalid, S::failed, EBADF);
  before_send(Point::poll_hangup, S::failed, EPIPE);
  before_send(Point::poll_deadline, S::failed, ETIMEDOUT);
  before_send(Point::send_short, S::indeterminate, EPROTO);
  std::cout << "PASS: owner socket pre-send faults 5/5\n";
  with_reply(Point::poll_interrupt, S::completed, 0);
  with_reply(Point::send_interrupt, S::completed, 0);
  with_reply(Point::send_again, S::completed, 0);
  with_reply(Point::receive_interrupt, S::completed, 0);
  with_reply(Point::receive_again, S::completed, 0);
  with_reply(Point::receive_error, S::indeterminate, EIO);
  with_reply(Point::unexpected_control, S::indeterminate, EPROTO);
  std::cout << "PASS: owner socket retry and receive faults 7/7\n";
  std::cout << "PASS: owner socket fault contracts 14/14 (local injected failures)\n";
  return 0;
} catch(const std::exception& e) { std::cerr << "FAIL: " << e.what() << '\n'; return 1; }
