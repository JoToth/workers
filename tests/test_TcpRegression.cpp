#include <catch2/catch_test_macros.hpp>
#include <Workers/multinode/connectors.hpp>
#include <Workers/multinode/options.hpp>
#include <Workers/queue/message.hpp>

#include <arpa/inet.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#include <signal.h>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <cstdio>
#include <string_view>
#include <thread>

using namespace std::chrono_literals;
namespace {
using Workers::Multinode::TcpOptions;
using Workers::Multinode::make_tcp;

// Reserve a port through the OS, then release it just before the listener starts.
std::uint16_t available_port() {
    const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return 0;
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = 0;
    const bool ok = ::bind(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0;
    socklen_t size = sizeof(address);
    const bool read = ok && ::getsockname(fd, reinterpret_cast<sockaddr*>(&address), &size) == 0;
    ::close(fd);
    return read ? ntohs(address.sin_port) : 0;
}

int connect_retry(std::uint16_t port) {
    for (int attempt = 0; attempt < 100; ++attempt) {
        int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd < 0) return -1;
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        address.sin_port = htons(port);
        if (::connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0) return fd;
        ::close(fd);
        std::this_thread::sleep_for(5ms);
    }
    return -1;
}

bool send_all(int fd, const void* data, std::size_t size) {
    const auto* p = static_cast<const char*>(data);
    while (size) {
        const auto n = ::send(fd, p, size, MSG_NOSIGNAL);
        if (n <= 0) return false;
        size -= static_cast<std::size_t>(n);
        p += n;
    }
    return true;
}

// Print phases directly to stderr; diagnostics remain visible if the child hangs.
void phase(std::string_view name) {
    constexpr std::string_view prefix = "[tcp-probe] ";
    (void)::write(STDERR_FILENO, prefix.data(), prefix.size());
    (void)::write(STDERR_FILENO, name.data(), name.size());
    (void)::write(STDERR_FILENO, "\n", 1);
}

// An isolated child protects Catch2 from intentional malformed-network-input crashes.
int isolated(const std::function<int()>& action) {
    // Avoid duplicated buffered Catch2 output after fork.
    std::fflush(nullptr);
    const pid_t pid = ::fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        phase("child: begin");
        const int rc = action();
        phase("child: returning from scenario");
        ::_exit(rc);
    }
    int status = 0;
    for (int retry = 0; retry < 500; ++retry) {
        const pid_t done = ::waitpid(pid, &status, WNOHANG);
        if (done == pid) return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
        if (done < 0) return -1;
        std::this_thread::sleep_for(10ms);
    }
    phase("parent: scenario timeout (5s), killing child");
    ::kill(pid, SIGKILL);
    ::waitpid(pid, &status, 0);
    return 124;
}

int round_trip() {
    const auto port = available_port();
    phase("loopback: reserve port");
    if (!port) return 10;
    TcpOptions server_opts{};
    server_opts.id = "tcp-regression-server";
    server_opts.listen_port = port;
    TcpOptions client_opts{};
    client_opts.id = "tcp-regression-client";
    client_opts.connect_host = "127.0.0.1";
    client_opts.connect_port = port;
    auto server = make_tcp(server_opts);
    auto client = make_tcp(client_opts);
    if (!server || !client) return 11;
    std::atomic<bool> received{false};
    phase("loopback: start server");
    server->start([&](const Workers::Queue::Message& message) {
        if (message.topic == "binary" && message.body == std::vector<std::uint8_t>{0, 255, 7, 0})
            received.store(true, std::memory_order_release);
    });
    std::this_thread::sleep_for(30ms);
    phase("loopback: start client");
    client->start([](const auto&){});
    std::this_thread::sleep_for(100ms);
    phase("loopback: publish message");
    client->publish(Workers::Queue::Message{"binary", {0, 255, 7, 0}});
    for (int i=0; i<200 && !received.load(std::memory_order_acquire); ++i)
        std::this_thread::sleep_for(5ms);
    const bool ok = received.load(std::memory_order_acquire);
    phase(ok ? "loopback: payload received" : "loopback: payload NOT received");
    phase("loopback: stopping client");
    client->stop();
    phase("loopback: client stopped");
    phase("loopback: stopping server");
    server->stop();
    phase("loopback: server stopped");
    return ok ? 0 : 12;
}

int oversized_frame() {
    // Keep RLIMIT_AS for ordinary builds to expose accidental giant allocations.
    // ASan and TSan reserve large virtual address ranges for their shadow memory,
    // so a 64 MiB RLIMIT_AS breaks the sanitizer runtime before the TCP check.
    // Both sanitizer variants still send the malformed UINT32_MAX frame and
    // require the server to reject it without crashing the isolated child.
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
    phase("oversized: sanitizer build, no RLIMIT_AS");
#elif defined(__has_feature)
#  if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
    phase("oversized: sanitizer build, no RLIMIT_AS");
#  else
    rlimit limit{};
    limit.rlim_cur = 64 * 1024 * 1024;
    limit.rlim_max = 64 * 1024 * 1024;
    phase("oversized: apply memory limit");
    if (::setrlimit(RLIMIT_AS, &limit) != 0) return 20;
#  endif
#else
    rlimit limit{};
    limit.rlim_cur = 64 * 1024 * 1024;
    limit.rlim_max = 64 * 1024 * 1024;
    phase("oversized: apply memory limit");
    if (::setrlimit(RLIMIT_AS, &limit) != 0) return 20;
#endif
    const auto port = available_port();
    if (!port) return 21;
    TcpOptions options{};
    options.id = "tcp-invalid-frame";
    options.listen_port = port;
    auto server = make_tcp(options);
    if (!server) return 22;
    phase("oversized: start server");
    server->start([](const auto&){});
    phase("oversized: connect raw client");
    const int fd = connect_retry(port);
    if (fd < 0) return 23;
    const std::uint32_t huge_topic = htonl(UINT32_MAX);
    const std::uint32_t empty_body = 0;
    if (!send_all(fd, &huge_topic, sizeof(huge_topic)) ||
        !send_all(fd, &empty_body, sizeof(empty_body))) return 24;
    phase("oversized: malformed header sent");
    std::this_thread::sleep_for(150ms);
    ::shutdown(fd, SHUT_RDWR);
    ::close(fd);
    // Contract: malformed lengths must be rejected without process termination.
    // Before the fix, the receiver thread allocates UINT32_MAX bytes and terminates.
    phase("oversized: stopping server");
    server->stop();
    phase("oversized: server stopped");
    return 0;
}
} // namespace

TEST_CASE("TCP loopback transfers binary payload unchanged", "[workers][tcp][regression]") {
    REQUIRE(isolated(round_trip) == 0);
}
TEST_CASE("Oversized TCP frame is rejected without terminating the host", "[workers][tcp][security]") {
    REQUIRE(isolated(oversized_frame) == 0);
}
