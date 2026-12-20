#include <Workers/Workers.hpp>
#include <Workers/multinode/connectors.hpp>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>
#include <sched.h>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <string_view>
#include <stdexcept>
#include <new>
#include <utility>
#include <iostream>
#include <thread>
#include <vector>
using namespace Workers;
using namespace Workers::Multinode;
using namespace std::chrono_literals;
#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " << #x << '\n'; std::abort(); } } while(false)
namespace {
struct Fd {
    int fd;
    ~Fd() { if (fd >= 0) ::close(fd); }
};
sockaddr_in address(std::uint16_t port) {
    sockaddr_in a{}; a.sin_family=AF_INET; a.sin_addr.s_addr=htonl(INADDR_LOOPBACK); a.sin_port=htons(port); return a;
}
std::uint16_t port() {
    Fd s{::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0)}; CHECK(s.fd>=0);
    auto a=address(0); CHECK(::bind(s.fd,reinterpret_cast<sockaddr*>(&a),sizeof(a))==0);
    socklen_t len=sizeof(a); CHECK(::getsockname(s.fd,reinterpret_cast<sockaddr*>(&a),&len)==0); return ntohs(a.sin_port);
}
template<class F> void await(F f) {
    auto deadline=std::chrono::steady_clock::now()+3s;
    while(!f() && std::chrono::steady_clock::now()<deadline) std::this_thread::sleep_for(2ms);
    CHECK(f());
}
int connect_raw(std::uint16_t p) {
    int result=-1;
    await([&]{ if(result>=0) return true; Fd s{::socket(AF_INET,SOCK_STREAM|SOCK_CLOEXEC,0)}; CHECK(s.fd>=0); auto a=address(p);
        if(::connect(s.fd,reinterpret_cast<sockaddr*>(&a),sizeof(a))==0) {result=s.fd;s.fd=-1;} return result>=0; });
    return result;
}
void raw_send(int fd, const void* p, std::size_t n) {
    auto* data=static_cast<const char*>(p);
    while(n) { auto sent=::send(fd,data,n,MSG_NOSIGNAL); CHECK(sent>0); data+=sent; n-=sent; }
}
void frame(int fd, std::string topic, std::vector<std::uint8_t> body) {
    auto t=htonl(topic.size()), b=htonl(body.size()); raw_send(fd,&t,4); raw_send(fd,&b,4);
    raw_send(fd,topic.data(),topic.size()); raw_send(fd,body.data(),body.size());
}
void check_cpu(std::size_t cpu) { cpu_set_t actual; CHECK(sched_getaffinity(0,sizeof(actual),&actual)==0); CHECK(CPU_COUNT(&actual)==1 && CPU_ISSET(cpu,&actual)); }
void quick(auto action) { auto start=std::chrono::steady_clock::now(); action(); CHECK(std::chrono::steady_clock::now()-start<2s); }
}
namespace { thread_local bool allocation_fault=false; }
void* operator new(std::size_t n) {
    if (std::exchange(allocation_fault,false)) throw std::bad_alloc();
    if (auto* p=std::malloc(n?n:1)) return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p,std::size_t) noexcept { std::free(p); }
int main() {
    TcpOptions fault_options{.id="fault",.listen_port=12345};
    auto fault_pool=create_pool(); CHECK(fault_pool);
    allocation_fault=true; auto a=make_tcp(fault_options,ThreadOptions{}); CHECK(!a && !allocation_fault);
    allocation_fault=true; auto b=make_tcp(fault_options,ThreadOptions{},fault_pool); CHECK(!b && !allocation_fault);
    CHECK(make_tcp(fault_options,ThreadOptions{})); CHECK(fault_pool.remove());

    { auto p=port(); auto self=make_tcp({.id="self-stop",.listen_port=p}); CHECK(self);
      std::atomic<bool> rejected=false;
      self->start([&](const Queue::Message&) { try { self->stop(); } catch(const std::runtime_error& e) { rejected=std::string_view(e.what())=="TCP connector cannot join its own I/O thread"; } });
      Fd peer{connect_raw(p)}; frame(peer.fd,"self",{}); await([&]{return rejected.load();}); self->stop(); }
    { auto p=port(); auto self=make_tcp({.id="managed-self-stop",.listen_port=p},ThreadOptions{}); CHECK(self);
      std::atomic<bool> rejected=false;
      self->start([&](const Queue::Message&) { try { self->stop(); } catch(const std::runtime_error& e) { rejected=std::string_view(e.what())=="TCP managed I/O thread cleanup pending"; } });
      Fd peer{connect_raw(p)}; frame(peer.fd,"self",{}); await([&]{return rejected.load();}); self->stop(); }
    cpu_set_t set; CHECK(sched_getaffinity(0,sizeof(set),&set)==0);
    std::size_t cpu=0; while(cpu<CPU_SETSIZE && !CPU_ISSET(cpu,&set)) ++cpu; CHECK(cpu<CPU_SETSIZE);
    ThreadOptions options{.affinity={cpu},.strict_affinity=true};
    auto pool=create_pool({.lanes=1}); CHECK(pool);
    auto p=port(); TcpOptions server_opt{.id="server",.listen_port=p};
    auto server=make_tcp(server_opt,options,pool); CHECK(server && server->id()=="server");
    std::atomic<int> received{};
    server->start([&](const Queue::Message& m){check_cpu(cpu); CHECK(m.topic=="binary" && m.body==std::vector<std::uint8_t>({0,255,7,0})); ++received;});
    CHECK(pool.owned_threads().value()==2); CHECK(pool.handled_threads().value()==0);
    {
        Fd peer{connect_raw(p)}; frame(peer.fd,"binary",{0,255,7,0}); await([&]{return received==1;});
        // Stop while a frame header is only partly received, not after EOF.
        const char partial=0; raw_send(peer.fd,&partial,1);
        quick([&]{CHECK(pool.stop());}); server->stop(); CHECK(pool.owned_threads().value()==1);
    }
    CHECK(pool.remove());
    // Legacy factory and managed client interoperate; concurrent publishers must
    // not interleave frame bytes. Retry handshake until the connection is ready.
    p=port(); auto legacy=make_tcp({.id="legacy",.listen_port=p});
    auto client=make_tcp({.id="client",.connect_host="127.0.0.1",.connect_port=p},options);
    CHECK(legacy && client); std::atomic<int> handshake{}, replies{}, frames{};
    legacy->start([&](const Queue::Message& m){
        if(m.topic=="hello") { ++handshake; legacy->publish({.topic="ack"}); }
        else {CHECK(m.topic=="data" && m.body.size()==4096 && m.body.front()==42 && m.body.back()==42); ++frames;}
    });
    // Wait until listening without consuming its single connection: connect is
    // asynchronous and the legacy factory has no readiness API.
    std::this_thread::sleep_for(60ms);
    client->start([&](const Queue::Message& m){check_cpu(cpu); CHECK(m.topic=="ack"); ++replies;});
    await([&]{if(replies) return true; client->publish({.topic="hello"}); return false;}); CHECK(handshake>0);
    std::vector<std::jthread> publishers;
    for(int i=0;i<4;++i) publishers.emplace_back([&]{for(int j=0;j<20;++j) client->publish({.topic="data",.body=std::vector<std::uint8_t>(4096,42)});});
    publishers.clear(); await([&]{return frames==80;}); quick([&]{client->stop();}); legacy->stop();
    // Stop before accept; restart same connector; removal before connector stop.
    auto pool2=create_pool(); CHECK(pool2); p=port(); auto idle=make_tcp({.id="idle",.listen_port=p},options,pool2); CHECK(idle);
    idle->start([](const auto&){std::abort();}); quick([&]{CHECK(pool2.stop());}); idle->stop(); CHECK(pool2.owned_threads().value()==1);
    CHECK(pool2.start()); idle->start([](const auto&){std::abort();}); quick([&]{CHECK(pool2.remove());}); idle->stop();
    bool threw=false; try {idle->start({});} catch(const std::runtime_error&) {threw=true;} CHECK(threw);
    auto invalid=make_tcp({.id="invalid",.listen_port=port()},ThreadOptions{.affinity={CPU_SETSIZE},.strict_affinity=true}); CHECK(invalid);
    threw=false; try {invalid->start({});} catch(const std::runtime_error&) {threw=true;} CHECK(threw); invalid->stop();
    CHECK(!make_tcp({.id="bad"},options));
    // A non-reading peer causes a blocked send; stop cancels it without closing
    // a descriptor while a publisher still uses it.
    p=port(); auto pool3=create_pool(); CHECK(pool3);
    auto blocked=make_tcp({.id="blocked",.listen_port=p},options,pool3); CHECK(blocked); std::atomic<bool> ready{},sending{},done{};
    blocked->start([&](const auto&){ready=true;}); Fd peer{connect_raw(p)}; frame(peer.fd,"ready",{}); await([&]{return ready.load();});
    std::jthread sender([&]{sending=true; blocked->publish({.topic="large",.body=std::vector<std::uint8_t>(16*1024*1024,1)}); done=true;});
    await([&]{return sending.load();}); std::this_thread::sleep_for(60ms); CHECK(!done); quick([&]{CHECK(pool3.stop()); sender.join();}); CHECK(done); blocked->stop(); CHECK(pool3.remove());
    // Oversized incoming header: no callback, no unbounded allocation.
    p=port(); auto malformed=make_tcp({.id="malformed",.listen_port=p},options); CHECK(malformed); malformed->start([](const auto&){std::abort();});
    {Fd raw{connect_raw(p)}; auto huge=htonl(UINT32_MAX); std::uint32_t zero=0; raw_send(raw.fd,&huge,4); raw_send(raw.fd,&zero,4); timeval timeout{2,0}; CHECK(setsockopt(raw.fd,SOL_SOCKET,SO_RCVTIMEO,&timeout,sizeof(timeout))==0); char b; CHECK(::recv(raw.fd,&b,1,0)==0);}
    malformed->stop();
    // Destructor stops an idle listener without an explicit stop call.
    auto destructor=make_tcp({.id="destructor",.listen_port=port()},options); CHECK(destructor); destructor->start({}); quick([&]{destructor.reset();});
    CHECK(stop());
}
