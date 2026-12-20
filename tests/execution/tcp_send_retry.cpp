// Deterministic publisher-only EAGAIN fault injection. Real loopback peer;
// the separately compiled production TCP source uses linker-local wrappers.
#include <Workers/Workers.hpp>
#include <Workers/multinode/connectors.hpp>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>
#include <poll.h>
#include <atomic>
#include <algorithm>
#include <iterator>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <thread>
using namespace Workers;
using namespace Workers::Multinode;
using namespace std::chrono_literals;
#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " << #x << '\n'; std::abort(); } } while(false)
namespace {
enum class Fault { none, once, blocked };
thread_local Fault fault = Fault::none;
thread_local bool publisher = false;
std::atomic<int> injected{}, blocked_polls{};
struct Fd { int fd; ~Fd() { if (fd >= 0) ::close(fd); } };
sockaddr_in address(unsigned short port) {
    sockaddr_in a{}; a.sin_family=AF_INET; a.sin_addr.s_addr=htonl(INADDR_LOOPBACK); a.sin_port=htons(port); return a;
}
template<class F> void await(F f) {
    auto deadline=std::chrono::steady_clock::now()+3s;
    while (!f() && std::chrono::steady_clock::now()<deadline) std::this_thread::sleep_for(1ms);
    CHECK(f());
}
}
extern "C" ssize_t __real_send(int,const void*,size_t,int);
extern "C" int __real_poll(pollfd*,nfds_t,int);
extern "C" ssize_t __wrap_send(int fd,const void* data,size_t n,int flags) {
    if (fault != Fault::none) {
        if (fault == Fault::once) fault=Fault::none;
        ++injected; errno=EAGAIN; return -1;
    }
    return __real_send(fd,data,n,flags);
}
extern "C" int __wrap_poll(pollfd* fds,nfds_t n,int timeout) {
    if (publisher && fault == Fault::blocked) {
        CHECK(n==1 && fds[0].events==POLLOUT && timeout>0 && timeout<=25);
        ++blocked_polls; std::this_thread::sleep_for(std::chrono::milliseconds(timeout)); return 0;
    }
    return __real_poll(fds,n,timeout);
}
int main() {
    Fd reserve{::socket(AF_INET,SOCK_STREAM|SOCK_CLOEXEC,0)}; CHECK(reserve.fd>=0);
    auto addr=address(0); CHECK(::bind(reserve.fd,reinterpret_cast<sockaddr*>(&addr),sizeof(addr))==0);
    socklen_t len=sizeof(addr); CHECK(::getsockname(reserve.fd,reinterpret_cast<sockaddr*>(&addr),&len)==0);
    CHECK(::close(reserve.fd)==0); reserve.fd=-1;
    auto pool=create_pool(); CHECK(pool);
    auto server=make_tcp({.id="retry",.listen_port=ntohs(addr.sin_port)},ThreadOptions{},pool); CHECK(server);
    std::atomic<bool> ready=false;
    server->start([&](const Queue::Message&){ready=true;});
    Fd peer{-1};
    await([&]{if(peer.fd>=0) return true; Fd candidate{::socket(AF_INET,SOCK_STREAM|SOCK_CLOEXEC,0)}; CHECK(candidate.fd>=0);
        if(::connect(candidate.fd,reinterpret_cast<sockaddr*>(&addr),sizeof(addr))==0) {peer.fd=candidate.fd;candidate.fd=-1;} return peer.fd>=0;});
    std::uint32_t empty[2]{}; CHECK(::send(peer.fd,empty,sizeof(empty),MSG_NOSIGNAL)==sizeof(empty)); await([&]{return ready.load();});
    // First EAGAIN must be retried and the complete frame must reach the peer.
    publisher=true; fault=Fault::once; server->publish({.topic="retry",.body={0,255}}); publisher=false;
    CHECK(injected==1);
    timeval timeout{2,0}; CHECK(::setsockopt(peer.fd,SOL_SOCKET,SO_RCVTIMEO,&timeout,sizeof(timeout))==0);
    unsigned char frame[15]{}; CHECK(::recv(peer.fd,frame,sizeof(frame),MSG_WAITALL)==sizeof(frame));
    const unsigned char expected[]{0,0,0,5,0,0,0,2,'r','e','t','r','y',0,255};
    CHECK(std::equal(std::begin(frame),std::end(frame),std::begin(expected)));
    // Second EAGAIN waits until cancellation; observe the poll before stopping.
    std::atomic<bool> done=false;
    std::jthread sender([&]{publisher=true;fault=Fault::blocked;server->publish({.topic="blocked"});done=true;});
    await([&]{return blocked_polls.load()>0;}); CHECK(!done); CHECK(pool.stop()); sender.join(); CHECK(done);
    CHECK(injected>=2); server->stop(); CHECK(pool.remove()); CHECK(stop());
}
