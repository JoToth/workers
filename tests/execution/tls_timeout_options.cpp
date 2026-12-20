#include <Workers/runtime/tls_authenticated_channel.hpp>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>
#include <chrono>
#include <cstdlib>
#include <future>
#include <iostream>
#include <thread>
using namespace Workers::runtime;
using Workers::timeout;
using namespace std::chrono_literals;
#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " << #x << '\n'; std::abort(); } } while (false)
namespace {
struct Fd { int fd; explicit Fd(int value):fd(value){CHECK(fd>=0);} ~Fd(){::close(fd);} Fd(const Fd&)=delete; };
struct Pair {
    Fd listener{::socket(AF_INET,SOCK_STREAM|SOCK_CLOEXEC,0)}, client{::socket(AF_INET,SOCK_STREAM|SOCK_CLOEXEC,0)}, server{connect_pair()};
    int connect_pair() {
        sockaddr_in a{}; a.sin_family=AF_INET; a.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
        CHECK(::bind(listener.fd,reinterpret_cast<sockaddr*>(&a),sizeof(a))==0);
        CHECK(::listen(listener.fd,1)==0);
        socklen_t len=sizeof(a); CHECK(::getsockname(listener.fd,reinterpret_cast<sockaddr*>(&a),&len)==0);
        CHECK(::connect(client.fd,reinterpret_cast<sockaddr*>(&a),sizeof(a))==0);
        return ::accept4(listener.fd,nullptr,nullptr,SOCK_CLOEXEC);
    }
};
std::string pem(const char* name) { return std::string(WORKERS_TLS_FIXTURE_DIR)+"/"+name+".pem"; }
TlsChannelOptions options(bool server) {
    return {pem("workers-test-root"),pem(server?"server":"client"),pem(server?"server.key":"client.key"),server?"client.example.test":"server.example.test",{}};
}
}
int main() {
    auto server_opts=options(true), client_opts=options(false);
    server_opts.handshake_timeout=10ms; server_opts.frame_timeout=10ms;
    server_opts.timeout.transport={.handshake=timeout::off,.frame=0ms};
    client_opts.timeout.transport={.handshake=1s,.frame=1s};
    Pair sockets;
    auto accepting=std::async(std::launch::async,[&]{return TlsAuthenticatedChannel::authenticate(sockets.server.fd,TlsChannelRole::server,server_opts);});
    CHECK(accepting.wait_for(80ms)==std::future_status::timeout);
    auto client=TlsAuthenticatedChannel::authenticate(sockets.client.fd,TlsChannelRole::client,client_opts);
    auto server=accepting.get(); CHECK(client && server);
    DomainTree tree;
    auto root=tree.root(); auto worker=tree.attach_worker(root); CHECK(worker);
    TlsSessionSource source(std::move(server),{root,*worker},1,root);
    auto receiving=std::async(std::launch::async,[&]{return source.receive();});
    CHECK(receiving.wait_for(80ms)==std::future_status::timeout);
    CHECK(client->send(1,1,{"timeout-options",{42}}));
    auto record=receiving.get(); CHECK(record && record->message.topic=="timeout-options" && record->message.body==std::vector<std::uint8_t>{42});
    CHECK(!source.failed());
    {
        Pair other;
        auto bad=server_opts; bad.timeout.transport.handshake=-1ms;
        CHECK(!TlsAuthenticatedChannel::authenticate(other.server.fd,TlsChannelRole::server,bad));
        bad=server_opts; bad.timeout.transport.frame=-1ms;
        CHECK(!TlsAuthenticatedChannel::authenticate(other.server.fd,TlsChannelRole::server,bad));
        bad=server_opts; bad.timeout.transport.handshake=20ms;
        CHECK(!TlsAuthenticatedChannel::authenticate(other.server.fd,TlsChannelRole::server,bad));
    }
}
