#include <Workers/process/process_worker.hpp>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <string>
#include <cerrno>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
#include <thread>
#include <future>
#include <latch>
#include <signal.h>

extern char** environ;

using namespace Workers::process;
using namespace std::chrono_literals;
namespace {
ProcessSpec spec(std::string mode = "echo") {
    ProcessSpec result; result.legacy_request_reply = true;
    result.executable = ECHO_CHILD_PATH;
    result.arguments = {std::move(mode)};
    result.startup_timeout = 100ms;
    result.request_timeout = 100ms;
    result.shutdown_timeout = 100ms;
    return result;
}
}
TEST_CASE("Process becomes running only after READY handshake", "[process][startup]") {
    ProcessWorker worker(spec());
    REQUIRE(worker.state() == State::created);
    REQUIRE(static_cast<bool>(worker.start()));
    REQUIRE(worker.state() == State::running);
    REQUIRE(static_cast<bool>(worker.shutdown()));
    REQUIRE(worker.state() == State::exited);
    REQUIRE(worker.exit().has_value());
}
TEST_CASE("Nonexistent executable reports spawn failure", "[process][startup]") {
    auto config=spec();
    config.executable="/this/path/must/not/exist/workers-child";
    ProcessWorker worker(config);
    REQUIRE(worker.start().code == ErrorCode::spawn_failed);
    REQUIRE(worker.state() == State::failed);
}
TEST_CASE("Missing READY times out and worker is killed and reaped", "[process][startup]") {
    ProcessWorker worker(spec("no-ready"));
    REQUIRE(worker.start().code == ErrorCode::startup_timeout);
    REQUIRE(worker.state() == State::failed);
    REQUIRE(worker.exit().has_value());
}
TEST_CASE("Wrong handshake message fails closed", "[process][startup]") {
    ProcessWorker worker(spec("bad-ready"));
    REQUIRE(worker.start().code == ErrorCode::handshake_failed);
    REQUIRE(worker.state() == State::failed);
}
TEST_CASE("Echo response keeps request ID and binary payload", "[process][ipc]") {
    ProcessWorker worker(spec());
    REQUIRE(static_cast<bool>(worker.start()));
    ByteBuffer input{std::byte{0},std::byte{0xff},std::byte{0x01}};
    const auto response=worker.request(input);
    REQUIRE(static_cast<bool>(response.status));
    REQUIRE(response.id == 1);
    REQUIRE(response.payload == input);
    const auto second=worker.request(input);
    REQUIRE(static_cast<bool>(second.status));
    REQUIRE(second.id == 2);
}
TEST_CASE("Oversized requests are rejected before transmission", "[process][bounds]") {
    auto config=spec(); config.max_frame_size=2;
    ProcessWorker worker(config);
    REQUIRE(static_cast<bool>(worker.start()));
    const ByteBuffer input(3,std::byte{1});
    REQUIRE(worker.request(input).status.code == ErrorCode::resource_limit);
    REQUIRE(worker.state() == State::running);
}
TEST_CASE("Request timeout has distinct category and invalidates channel", "[process][timeout]") {
    ProcessWorker worker(spec("hang"));
    REQUIRE(static_cast<bool>(worker.start()));
    const ByteBuffer input{std::byte{1}};
    REQUIRE(worker.request(input).status.code == ErrorCode::request_timeout);
    REQUIRE(worker.state() == State::killed);
}
// TSan regression: shutdown must never close a descriptor while the receiver
// is blocked in recv(), or while a concurrent request is using send().
TEST_CASE("Shutdown joins receiver and drains concurrent socket I/O", "[process][shutdown][tsan]") {
    for (int iteration = 0; iteration < 16; ++iteration) {
        auto config = spec("hang");
        config.request_timeout = 2000ms;
        config.shutdown_timeout = 30ms;
        ProcessWorker worker(config);
        REQUIRE(static_cast<bool>(worker.start()));
        const ByteBuffer payload{std::byte{0x41}};
        std::latch started(2);
        auto pending = std::async(std::launch::async, [&] {
            started.count_down();
            started.wait();
            return worker.request(payload);
        });
        started.count_down();
        started.wait();
        const auto result = worker.shutdown();
        // An in-flight request may fail because the worker is stopping, but
        // it must terminate promptly without a race or a dangling descriptor.
        REQUIRE(pending.wait_for(3s) == std::future_status::ready);
        (void)pending.get();
        REQUIRE(worker.state() != State::running);
        REQUIRE((result.code == ErrorCode::none || result.code == ErrorCode::shutdown_timeout));
    }
}

TEST_CASE("Non-cooperative shutdown escalates to kill", "[process][shutdown]") {
    ProcessWorker worker(spec("ignore-shutdown"));
    REQUIRE(static_cast<bool>(worker.start()));
    REQUIRE(worker.shutdown().code == ErrorCode::shutdown_timeout);
    REQUIRE(worker.state() == State::killed);
    REQUIRE(worker.exit().has_value());
    REQUIRE(worker.exit()->kind == ExitKind::terminated_by_parent);
}
TEST_CASE("Destroyed worker owns and reaps child", "[process][ownership]") {
    for (int i=0;i<8;++i) {
        ProcessWorker worker(spec());
        REQUIRE(static_cast<bool>(worker.start()));
    }
}

namespace {
int execute_descriptor_probe(const char* scenario) {
    char* const args[] = {const_cast<char*>(FD_PROBE_PATH), const_cast<char*>(scenario),
                          const_cast<char*>(ECHO_CHILD_PATH), nullptr};
    pid_t child = -1;
    const int spawn_result = ::posix_spawn(&child, FD_PROBE_PATH, nullptr, nullptr, args, environ);
    if (spawn_result != 0) return -1;
    int status = 0;
    pid_t wait_result = -1;
    do { wait_result = ::waitpid(child, &status, 0); } while (wait_result == -1 && errno == EINTR);
    if (wait_result != child || !WIFEXITED(status)) return -1;
    return WEXITSTATUS(status);

}
}

TEST_CASE("Child IPC remains open when socketpair allocates descriptor 3", "[process][fd][security]") {
    // The child executable communicates READY using descriptor 3.
    // When socketpair yields (3,4), dup2(4,3) must work and survive exec.
    REQUIRE(execute_descriptor_probe("fd3") == 0);
}

TEST_CASE("Unrelated inheritable parent descriptors are not leaked to worker", "[process][fd][security]") {
    // The probe explicitly opens an inheritable fd 50. Its child must not see it.
    REQUIRE(execute_descriptor_probe("inheritance") == 0);
}

// The parent must notice a child exit even if no request or shutdown is issued.
// Merely caching `running` until the next request is insufficient.
TEST_CASE("Parent observes normal child exit without requiring an IPC request", "[process][exit][red]") {
    ProcessWorker worker(spec("exit-after-ready"));
    REQUIRE(static_cast<bool>(worker.start()));
    const auto until = std::chrono::steady_clock::now() + 500ms;
    while (worker.state() == State::running && std::chrono::steady_clock::now() < until)
        std::this_thread::sleep_for(5ms);
    REQUIRE(worker.state() == State::exited);
    REQUIRE(worker.exit().has_value());
    REQUIRE(worker.exit()->kind == ExitKind::exited);
    REQUIRE(worker.exit()->exit_code == 23);
}

TEST_CASE("Parent observes signaled child death without requiring an IPC request", "[process][exit][red]") {
    ProcessWorker worker(spec("signal-after-ready"));
    REQUIRE(static_cast<bool>(worker.start()));
    const auto until = std::chrono::steady_clock::now() + 500ms;
    while (worker.state() == State::running && std::chrono::steady_clock::now() < until)
        std::this_thread::sleep_for(5ms);
    REQUIRE(worker.state() == State::crashed);
    REQUIRE(worker.exit().has_value());
    REQUIRE(worker.exit()->kind == ExitKind::signaled);
    REQUIRE(worker.exit()->signal == SIGKILL);
}

// Protocol contract tests operate on a local socketpair, with no child process,
// so malformed frames and backpressure can be reproduced deterministically.
#include "../../src/process/protocol.hpp"
#include <array>
#include <sys/socket.h>
#include <fcntl.h>

namespace {
struct SocketPair {
    int ends[2]{-1, -1};
    SocketPair() { REQUIRE(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, ends) == 0); }
    ~SocketPair() { for (const int fd : ends) if (fd >= 0) ::close(fd); }
    SocketPair(const SocketPair&) = delete;
    SocketPair& operator=(const SocketPair&) = delete;
};

void write_bytes(int fd, std::span<const std::byte> bytes) {
    while (!bytes.empty()) {
        const auto count = ::send(fd, bytes.data(), bytes.size(), MSG_NOSIGNAL);
        REQUIRE(count > 0);
        bytes = bytes.subspan(static_cast<std::size_t>(count));
    }
}
}

TEST_CASE("Truncated response frame is rejected as a protocol violation", "[process][protocol][coverage]") {
    SocketPair pair;
    // little-endian version=1, type=response(3), payload length=4, id=17
    const std::array<std::byte, 18> truncated{
        std::byte{1},std::byte{0},std::byte{3},std::byte{0},
        std::byte{4},std::byte{0},std::byte{0},std::byte{0},
        std::byte{17},std::byte{0},std::byte{0},std::byte{0},
        std::byte{0},std::byte{0},std::byte{0},std::byte{0},
        std::byte{0xaa},std::byte{0xbb}
    };
    write_bytes(pair.ends[0], truncated);
    REQUIRE(::shutdown(pair.ends[0], SHUT_WR) == 0);
    Workers::process::detail::Frame frame{};
    const auto status = Workers::process::detail::read_frame(
        pair.ends[1], frame, 32, std::chrono::steady_clock::now() + 500ms);
    REQUIRE(status.code == ErrorCode::protocol_error);
}

TEST_CASE("Unknown mandatory frame version is rejected before payload dispatch", "[process][protocol][coverage]") {
    SocketPair pair;
    const std::array<std::byte, 16> header{
        std::byte{2},std::byte{0},std::byte{3},std::byte{0},
        std::byte{0},std::byte{0},std::byte{0},std::byte{0},
        std::byte{17},std::byte{0},std::byte{0},std::byte{0},
        std::byte{0},std::byte{0},std::byte{0},std::byte{0}
    };
    write_bytes(pair.ends[0], header);
    Workers::process::detail::Frame frame{};
    const auto status = Workers::process::detail::read_frame(
        pair.ends[1], frame, 32, std::chrono::steady_clock::now() + 500ms);
    REQUIRE(status.code == ErrorCode::protocol_error);
}

TEST_CASE("Write deadline expiration is reported as a request timeout", "[process][protocol][red]") {
    SocketPair pair;
    // Fill the outbound socket until it is backpressured. No reader drains it.
    // MSG_DONTWAIT ensures that the fixture cannot hang independently of the API.
    std::array<std::byte, 4096> fill{};
    std::size_t bytes_filled = 0;
    for (;;) {
        const auto sent = ::send(pair.ends[0], fill.data(), fill.size(), MSG_DONTWAIT | MSG_NOSIGNAL);
        if (sent > 0) { bytes_filled += static_cast<std::size_t>(sent); continue; }
        REQUIRE(sent == -1);
        REQUIRE((errno == EAGAIN || errno == EWOULDBLOCK));
        break;
    }
    REQUIRE(bytes_filled > 0);
    Workers::process::detail::Frame frame{Workers::process::detail::Type::request, 1, {std::byte{0x42}}};
    const auto status = Workers::process::detail::write_frame(
        pair.ends[0], frame, std::chrono::steady_clock::now() + 40ms);
    REQUIRE(status.code == ErrorCode::request_timeout);
}


// preview.7: error-path coverage. These tests exercise protocol failure
// behavior without a helper process or timing-dependent fault injection.
TEST_CASE("Truncated IPC header is rejected as a protocol error", "[process][protocol][red]") {
    SocketPair pair;
    const std::array<std::byte, 5> partial_header{
        std::byte{1}, std::byte{0}, std::byte{3}, std::byte{0}, std::byte{0}
    };
    write_bytes(pair.ends[0], partial_header);
    REQUIRE(::shutdown(pair.ends[0], SHUT_WR) == 0);

    Workers::process::detail::Frame frame{};
    const auto status = Workers::process::detail::read_frame(
        pair.ends[1], frame, 32, std::chrono::steady_clock::now() + 500ms);
    REQUIRE(status.code == ErrorCode::protocol_error);
}

TEST_CASE("Invalid IPC descriptor reports transport failure", "[process][protocol][coverage]") {
    Workers::process::detail::Frame frame{};
    const auto status = Workers::process::detail::read_frame(
        -1, frame, 32, std::chrono::steady_clock::now() + 100ms);
    REQUIRE(status.code == ErrorCode::transport_error);
}

TEST_CASE("A non-requesting worker is rejected without allocating a request ID", "[process][lifecycle][coverage]") {
    ProcessWorker worker(spec());
    const ByteBuffer payload{std::byte{0x42}};
    const auto response = worker.request(payload);
    REQUIRE(response.status.code == ErrorCode::worker_exited);
    REQUIRE(response.id == 0);
    REQUIRE(worker.state() == State::created);
}

TEST_CASE("Incomplete IPC payload deadline preserves timeout classification", "[process][protocol][coverage]") {
    SocketPair pair;
    // version=1, type=response=3, payload length=4, id=17.
    const std::array<std::byte, 18> partial{
        std::byte{1},std::byte{0},std::byte{3},std::byte{0},
        std::byte{4},std::byte{0},std::byte{0},std::byte{0},
        std::byte{17},std::byte{0},std::byte{0},std::byte{0},
        std::byte{0},std::byte{0},std::byte{0},std::byte{0},
        std::byte{0xaa},std::byte{0xbb}
    };
    write_bytes(pair.ends[0], partial);
    // Do not close the writer: the remaining two bytes must time out, not EOF.
    Workers::process::detail::Frame frame{};
    const auto status = Workers::process::detail::read_frame(
        pair.ends[1], frame, 32, std::chrono::steady_clock::now() + 25ms);
    REQUIRE(status.code == ErrorCode::request_timeout);
}

TEST_CASE("Process Status bool reflects error category", "[process][status][coverage]") {
    const Status ok{};
    const Status failed{ErrorCode::transport_error, "IO error"};
    REQUIRE(static_cast<bool>(ok));
    REQUIRE_FALSE(static_cast<bool>(failed));
}

// Phase 1 acceptance RED: two independent callers must both be able to send
// before either response arrives. The child reads two frames and intentionally
// returns responses in reverse order, so matching merely by arrival order fails.
TEST_CASE("Concurrent process requests remain in flight and correlate reversed responses",
          "[process][multiplex][phase1][red]") {
    auto config = spec("two-in-flight-reversed");
    config.startup_timeout = 1000ms;
    config.request_timeout = 1800ms;
    config.shutdown_timeout = 500ms;
    ProcessWorker worker(config);
    REQUIRE(static_cast<bool>(worker.start()));

    const ByteBuffer left{std::byte{0x11}, std::byte{0x12}};
    const ByteBuffer right{std::byte{0x21}, std::byte{0x22}, std::byte{0x23}};
    std::latch simultaneous_start(3);
    auto submit = [&](ByteBuffer payload) {
        return std::async(std::launch::async, [&, payload = std::move(payload)] {
            simultaneous_start.count_down();
            simultaneous_start.wait();
            return worker.request(payload);
        });
    };
    auto a = submit(left);
    auto b = submit(right);
    simultaneous_start.count_down();
    simultaneous_start.wait();

    const Response first = a.get();
    const Response second = b.get();
    INFO("first status=" << static_cast<int>(first.status.code)
         << ", second status=" << static_cast<int>(second.status.code));
    REQUIRE(static_cast<bool>(first.status));
    REQUIRE(static_cast<bool>(second.status));
    REQUIRE(first.id != second.id);
    REQUIRE(first.payload == left);
    REQUIRE(second.payload == right);
    REQUIRE(worker.state() == State::running);
    REQUIRE(static_cast<bool>(worker.shutdown()));
}

// Phase 1 RED — launch configuration is an observable worker-process contract.
// Concepts keep the RED suite compilable while the ProcessSpec API is absent.
// Once the fields exist, the same tests exercise actual child process behavior.
namespace {
template <typename T>
concept HasEnvironmentConfig = requires(T s) {
    s.environment = std::vector<std::string>{"WORKERS_PHASE1_PROBE=from_spec"};
};
template <typename T>
concept HasWorkingDirectoryConfig = requires(T s) {
    s.working_directory = std::optional<std::filesystem::path>{"/tmp"};
};
template <typename T>
concept HasStdioConfig = requires(T s) {
    s.stdin_policy;
    s.stdout_policy;
    s.stderr_policy;
};
}

TEST_CASE("Phase 1 allows explicit worker environment", "[process][phase1][launch][red]") {
    INFO("ProcessSpec must support explicit child environment; parent process environment is not a substitute");
    REQUIRE(HasEnvironmentConfig<ProcessSpec>);
    auto check = []<typename S>(S config) {
        if constexpr (HasEnvironmentConfig<S>) {
            config.environment = {"WORKERS_PHASE1_PROBE=from_spec"};
            config.arguments = {"report-env"};
            ProcessWorker worker(config);
            REQUIRE(static_cast<bool>(worker.start()));
            const auto reply = worker.request(ByteBuffer{std::byte{0x42}});
            REQUIRE(static_cast<bool>(reply.status));
            const std::string actual(reinterpret_cast<const char*>(reply.payload.data()), reply.payload.size());
            REQUIRE(actual == "from_spec");
            REQUIRE(static_cast<bool>(worker.shutdown()));
        }
    };
    check(spec());
}

TEST_CASE("Phase 1 allows an explicit child working directory", "[process][phase1][launch][red]") {
    INFO("ProcessSpec must allow configuring the child CWD independently of the parent");
    REQUIRE(HasWorkingDirectoryConfig<ProcessSpec>);
    auto check = []<typename S>(S config) {
        if constexpr (HasWorkingDirectoryConfig<S>) {
            config.working_directory = std::filesystem::temp_directory_path();
            config.arguments = {"report-cwd"};
            ProcessWorker worker(config);
            REQUIRE(static_cast<bool>(worker.start()));
            const auto reply = worker.request(ByteBuffer{std::byte{0x42}});
            REQUIRE(static_cast<bool>(reply.status));
            const std::string actual(reinterpret_cast<const char*>(reply.payload.data()), reply.payload.size());
            REQUIRE(std::filesystem::equivalent(actual, *config.working_directory));
            REQUIRE(static_cast<bool>(worker.shutdown()));
        }
    };
    check(spec());
}

TEST_CASE("Phase 1 exposes independent stdin stdout and stderr policies", "[process][phase1][stdio][red]") {
    INFO("Separate stdio policies must be configurable, not implicitly inherited");
    REQUIRE(HasStdioConfig<ProcessSpec>);
    auto config = spec();
    config.arguments = {"report-stdio"};
    config.stdin_policy = StdioPolicy::null_device;
    config.stdout_policy = StdioPolicy::inherit;
    config.stderr_policy = StdioPolicy::null_device;
    ProcessWorker worker(config);
    REQUIRE(static_cast<bool>(worker.start()));
    const auto reply = worker.request(ByteBuffer{std::byte{0x42}});
    REQUIRE(static_cast<bool>(reply.status));
    const std::string actual(reinterpret_cast<const char*>(reply.payload.data()), reply.payload.size());
    REQUIRE(actual == "N-N");
    REQUIRE(static_cast<bool>(worker.shutdown()));
}

TEST_CASE("Phase 1 stdio null policy is independent for every descriptor", "[process][phase1][stdio]") {
    for (int null_fd = 0; null_fd < 3; ++null_fd) {
        auto config = spec();
        config.arguments = {"report-stdio"};
        config.stdin_policy  = null_fd == 0 ? StdioPolicy::null_device : StdioPolicy::inherit;
        config.stdout_policy = null_fd == 1 ? StdioPolicy::null_device : StdioPolicy::inherit;
        config.stderr_policy = null_fd == 2 ? StdioPolicy::null_device : StdioPolicy::inherit;
        ProcessWorker worker(config);
        REQUIRE(static_cast<bool>(worker.start()));
        const auto reply = worker.request(ByteBuffer{std::byte{0x42}});
        REQUIRE(static_cast<bool>(reply.status));
        const std::string actual(reinterpret_cast<const char*>(reply.payload.data()),reply.payload.size());
        REQUIRE(actual.size() == 3);
        REQUIRE(actual.at(null_fd) == 'N');
        REQUIRE(static_cast<bool>(worker.shutdown()));
    }
}

TEST_CASE("Phase 1 rejects malformed explicit environment", "[process][phase1][launch]") {
    auto config = spec();
    config.environment = {"MISSING_EQUALS"};
    ProcessWorker worker(config);
    const auto result = worker.start();
    REQUIRE(result.code == ErrorCode::invalid_configuration);
}

TEST_CASE("Unsupported stdio policy fails closed during spawn setup", "[process][phase1][stdio][coverage]") {
    // An enum can arrive from deserialization or an explicit cast. Reject
    // unsupported values instead of silently inheriting the descriptor.
    for (int descriptor = 0; descriptor < 3; ++descriptor) {
        auto config = spec();
        const auto invalid_policy = static_cast<StdioPolicy>(-1);
        if (descriptor == 0) config.stdin_policy = invalid_policy;
        if (descriptor == 1) config.stdout_policy = invalid_policy;
        if (descriptor == 2) config.stderr_policy = invalid_policy;
        ProcessWorker worker(config);
        const auto result = worker.start();
        REQUIRE(result.code == ErrorCode::spawn_failed);
        REQUIRE(worker.state() == State::failed);
    }
}
