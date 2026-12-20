#include <catch2/catch_test_macros.hpp>
#include <Workers/multinode/connectors.hpp>
#include <Workers/multinode/registry.hpp>
#include <Workers/multinode/options.hpp>
#include <Workers/queue/message.hpp>

#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <thread>
#include <vector>

using namespace std::chrono_literals;
namespace {
std::uint16_t ephemeral_port() {
    const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return 0;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    const bool bound = ::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0;
    socklen_t len = sizeof(addr);
    const bool queried = bound && ::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len) == 0;
    ::close(fd);
    return queried ? ntohs(addr.sin_port) : 0;
}
}

// Unlike the hostile-input regression tests, this runs in the Catch2 process.
// Normal process exit writes its production .gcda counters for gcov.
TEST_CASE("TCP loopback delivery is exercised in the instrumented process", "[workers][tcp][coverage]") {
    const auto port = ephemeral_port();
    REQUIRE(port != 0);
    Workers::Multinode::TcpOptions server_options{};
    server_options.id = "coverage-server";
    server_options.listen_port = port;
    Workers::Multinode::TcpOptions client_options{};
    client_options.id = "coverage-client";
    client_options.connect_host = "127.0.0.1";
    client_options.connect_port = port;

    auto server = Workers::Multinode::make_tcp(server_options);
    auto client = Workers::Multinode::make_tcp(client_options);
    REQUIRE(server != nullptr);
    REQUIRE(client != nullptr);
    CHECK(server->id() == "coverage-server");
    CHECK(client->id() == "coverage-client");

    std::atomic<bool> received{false};
    server->start([&](const Workers::Queue::Message& message) {
        if (message.topic == "coverage" && message.body == std::vector<std::uint8_t>{0, 1, 255})
            received.store(true, std::memory_order_release);
    });
    std::this_thread::sleep_for(30ms);
    client->start([](const auto&) {});
    std::this_thread::sleep_for(100ms);
    client->publish(Workers::Queue::Message{"coverage", {0, 1, 255}});

    for (int attempt = 0; attempt < 200 && !received.load(std::memory_order_acquire); ++attempt)
        std::this_thread::sleep_for(5ms);
    const bool delivered = received.load(std::memory_order_acquire);
    // Ensure threads are stopped before assertions; no Catch2 calls inside callbacks.
    client->stop();
    server->stop();
    REQUIRE(delivered);
}

TEST_CASE("Built-in TCP factory is registered and creates a connector", "[workers][multinode][coverage]") {
    Workers::Multinode::Registry registry;
    Workers::Multinode::register_builtin_connectors(registry);
    REQUIRE(registry.has("tcp"));
    Workers::Multinode::TcpOptions options{};
    options.id = "factory-coverage";
    options.listen_port = ephemeral_port();
    REQUIRE(options.listen_port != 0);
    auto connector = registry.create("tcp", options);
    REQUIRE(connector != nullptr);
    CHECK(connector->id() == "factory-coverage");
    connector->stop();

    // A connector must select exactly one of server or client mode.
    Workers::Multinode::TcpOptions invalid{};
    invalid.id = "invalid-factory-coverage";
    REQUIRE(registry.create("tcp", invalid) == nullptr);
}
