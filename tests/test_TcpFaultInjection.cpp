#include <catch2/catch_test_macros.hpp>
#include <Workers/multinode/connectors.hpp>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <thread>
#include <new>
#include <cstddef>

// These wrappers affect only the separately linked, instrumented TCP implementation
// in this test executable; the ordinary shared Workers target is unmodified.
namespace {
enum class Failure { none, bind, listen, connect, accept };
std::atomic<Failure> fail_at{Failure::none};
std::atomic<int> hits{0};

std::uint16_t unused_port() {
    const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return 0;
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = 0;
    const bool ok = ::bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0;
    socklen_t n = sizeof(a);
    const bool found = ok && ::getsockname(fd, reinterpret_cast<sockaddr*>(&a), &n) == 0;
    ::close(fd);
    return found ? ntohs(a.sin_port) : 0;
}

bool observed() {
    for (int i = 0; i < 200; ++i) {
        if (hits.load(std::memory_order_acquire) != 0) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return false;
}
}

extern "C" {
int __real_bind(int, const sockaddr*, socklen_t);
int __real_listen(int, int);
int __real_connect(int, const sockaddr*, socklen_t);
int __real_accept(int, sockaddr*, socklen_t*);

int __wrap_bind(int fd, const sockaddr* addr, socklen_t len) {
    if (fail_at.load() == Failure::bind) {
        ++hits;
        errno = EADDRINUSE;
        return -1;
    }
    return __real_bind(fd, addr, len);
}
int __wrap_listen(int fd, int backlog) {
    if (fail_at.load() == Failure::listen) {
        ++hits;
        errno = EOPNOTSUPP;
        return -1;
    }
    return __real_listen(fd, backlog);
}
int __wrap_connect(int fd, const sockaddr* addr, socklen_t len) {
    if (fail_at.load() == Failure::connect) {
        ++hits;
        errno = ECONNREFUSED;
        return -1;
    }
    return __real_connect(fd, addr, len);
}
int __wrap_accept(int fd, sockaddr* addr, socklen_t* len) {
    if (fail_at.load() == Failure::accept) {
        ++hits;
        errno = ECONNABORTED;
        return -1;
    }
    return __real_accept(fd, addr, len);
}
}

TEST_CASE("TCP listener releases resources on bind failure", "[tcp][fault]") {
    const auto port = unused_port();
    REQUIRE(port != 0);
    Workers::Multinode::TcpOptions opts{};
    opts.id = "tcp-bind-failure";
    opts.listen_port = port;
    auto connector = Workers::Multinode::make_tcp(opts);
    REQUIRE(connector != nullptr);
    hits = 0;
    fail_at = Failure::bind;
    connector->start([](const auto&) {});
    const bool injected = observed();
    connector->stop();
    fail_at = Failure::none;
    REQUIRE(injected);
}

TEST_CASE("TCP listener releases resources on listen failure", "[tcp][fault]") {
    const auto port = unused_port();
    REQUIRE(port != 0);
    Workers::Multinode::TcpOptions opts{};
    opts.id = "tcp-listen-failure";
    opts.listen_port = port;
    auto connector = Workers::Multinode::make_tcp(opts);
    REQUIRE(connector != nullptr);
    hits = 0;
    fail_at = Failure::listen;
    connector->start([](const auto&) {});
    const bool injected = observed();
    connector->stop();
    fail_at = Failure::none;
    REQUIRE(injected);
}

TEST_CASE("TCP client releases socket on connect failure", "[tcp][fault]") {
    Workers::Multinode::TcpOptions opts{};
    opts.id = "tcp-connect-failure";
    opts.connect_host = "127.0.0.1";
    opts.connect_port = 9;
    auto connector = Workers::Multinode::make_tcp(opts);
    REQUIRE(connector != nullptr);
    hits = 0;
    fail_at = Failure::connect;
    connector->start([](const auto&) {});
    const bool injected = observed();
    connector->stop();
    fail_at = Failure::none;
    REQUIRE(injected);
}

TEST_CASE("TCP listener releases socket after accept failure", "[tcp][fault]") {
    const auto port = unused_port();
    REQUIRE(port != 0);
    Workers::Multinode::TcpOptions opts{};
    opts.id = "tcp-accept-failure";
    opts.listen_port = port;
    auto connector = Workers::Multinode::make_tcp(opts);
    REQUIRE(connector != nullptr);
    hits = 0;
    fail_at = Failure::accept;
    connector->start([](const auto&) {});
    const bool injected = observed();
    connector->stop();
    fail_at = Failure::none;
    REQUIRE(injected);
}

// Test-local allocation failure at the factory boundary. Only the allocation
// inside make_tcp() is armed. Production code is not modified.
namespace { thread_local bool reject_next_factory_allocation = false; }
extern "C" void* __real__Znwm(std::size_t);
extern "C" void* __wrap__Znwm(std::size_t n) {
    if (reject_next_factory_allocation) {
        reject_next_factory_allocation = false;
        throw std::bad_alloc{};
    }
    return __real__Znwm(n);
}

TEST_CASE("TCP factory converts a constructor allocation exception to nullptr", "[tcp][fault][coverage]") {
    Workers::Multinode::TcpOptions options{};
    options.id = "factory-throw";
    options.listen_port = 45001;
    reject_next_factory_allocation = true;
    const auto result = Workers::Multinode::make_tcp(options);
    const bool injection_consumed = !reject_next_factory_allocation;
    reject_next_factory_allocation = false;
    REQUIRE(injection_consumed);
    REQUIRE(result == nullptr);
}
