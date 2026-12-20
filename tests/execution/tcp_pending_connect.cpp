// Deterministic linker-local fault injection: the production TCP source is
// compiled into this executable. No network routing or DNS timing assumption.
#include <Workers/Workers.hpp>
#include <Workers/multinode/connectors.hpp>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <poll.h>
#include <sys/socket.h>
#include <thread>
using namespace Workers;
using namespace Workers::Multinode;
using namespace std::chrono_literals;
#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " << #x << '\n'; std::abort(); } } while(false)
namespace {
std::atomic<int> connects{}, polls{};
}
extern "C" int __wrap_connect(int, const sockaddr*, socklen_t) {
    ++connects; errno=EINPROGRESS; return -1;
}
extern "C" int __wrap_poll(pollfd*, nfds_t, int timeout) {
    CHECK(timeout>0 && timeout<=25); ++polls;
    std::this_thread::sleep_for(std::chrono::milliseconds(timeout)); return 0;
}
int main() {
    auto pool=create_pool(); CHECK(pool);
    auto client=make_tcp({.id="pending",.connect_host="127.0.0.1",.connect_port=9},ThreadOptions{},pool); CHECK(client);
    client->start([](const auto&){std::abort();});
    const auto deadline=std::chrono::steady_clock::now()+2s;
    while(!polls && std::chrono::steady_clock::now()<deadline) std::this_thread::sleep_for(1ms);
    CHECK(connects==1 && polls>0); CHECK(pool.owned_threads().value()==2);
    auto start=std::chrono::steady_clock::now(); CHECK(pool.stop()); CHECK(std::chrono::steady_clock::now()-start<1s);
    client->stop(); CHECK(pool.owned_threads().value()==1); CHECK(pool.remove()); CHECK(stop());
}
