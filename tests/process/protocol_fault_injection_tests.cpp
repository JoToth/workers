#include "../../src/process/protocol.hpp"
#include <catch2/catch_test_macros.hpp>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <stdexcept>

namespace {
using namespace Workers::process;
using namespace Workers::process::detail;
using Clock = std::chrono::steady_clock;

enum class PollFault { none, interrupted_once, failed_once };
thread_local PollFault active_fault = PollFault::none;
thread_local unsigned injected_calls = 0;

struct SocketPair {
    int fds[2]{-1, -1};
    SocketPair() { REQUIRE(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, fds) == 0); }
    ~SocketPair() { for (auto fd : fds) if (fd >= 0) ::close(fd); }
    SocketPair(const SocketPair&) = delete;
    SocketPair& operator=(const SocketPair&) = delete;
};

struct PollInjection {
    explicit PollInjection(PollFault kind) { active_fault = kind; injected_calls = 0; }
    ~PollInjection() { active_fault = PollFault::none; }
};
} // namespace

extern "C" int __real_poll(struct pollfd*, nfds_t, int);
extern "C" int __wrap_poll(struct pollfd* fds, nfds_t n, int timeout) {
    if (active_fault != PollFault::none) {
        const auto fault = active_fault;
        active_fault = PollFault::none;
        ++injected_calls;
        errno = fault == PollFault::interrupted_once ? EINTR : EIO;
        return -1;
    }
    return __real_poll(fds, n, timeout);
}

TEST_CASE("Interrupted IPC poll retries and preserves a complete frame", "[process][fault-injection]") {
    SocketPair s;
    const Frame sent{Type::response, 17, ByteBuffer{std::byte{0x00}, std::byte{0xff}}};
    REQUIRE(static_cast<bool>(write_frame(s.fds[0], sent, Clock::now() + std::chrono::seconds(1))));
    Frame received{};
    PollInjection fault{PollFault::interrupted_once};
    const auto status = read_frame(s.fds[1], received, 4096, Clock::now() + std::chrono::seconds(1));
    REQUIRE(injected_calls == 1);
    REQUIRE(static_cast<bool>(status));
    REQUIRE(received.type == sent.type);
    REQUIRE(received.id == sent.id);
    REQUIRE(received.payload == sent.payload);
}

TEST_CASE("IPC poll system failure is a transport error, not a deadline", "[process][fault-injection]") {
    SocketPair s;
    Frame received{};
    PollInjection fault{PollFault::failed_once};
    const auto status = read_frame(s.fds[1], received, 4096, Clock::now() + std::chrono::seconds(1));
    REQUIRE(injected_calls == 1);
    REQUIRE(status.code == ErrorCode::transport_error);
}

// Independent send/recv faults cover the post-poll I/O error branches.
// Linux --wrap leaves the actual production implementation unmodified.
namespace {
enum class IoFault { none, interrupted, would_block, failed };
thread_local IoFault send_fault = IoFault::none;
thread_local IoFault recv_fault = IoFault::none;
thread_local unsigned send_injections = 0;
thread_local bool throw_during_payload_send = false;
thread_local unsigned payload_throw_count = 0;
thread_local unsigned recv_injections = 0;
// ProcessWorker reads replies on a dedicated receiver thread. A thread_local
// injection armed by the Catch2 thread cannot reach that reader. Keep the
// ordinary protocol-level injection thread-local, and use a separate, one-shot
// cross-thread injection only for the ProcessWorker transport test.
std::atomic<IoFault> receiver_recv_fault{IoFault::none};
std::atomic<unsigned> receiver_recv_injections{0};
int fault_errno(IoFault fault) {
    if (fault == IoFault::interrupted) return EINTR;
    if (fault == IoFault::would_block) return EAGAIN;
    return EIO;
}
} // namespace
extern "C" ssize_t __real_send(int, const void*, size_t, int);
extern "C" ssize_t __real_recv(int, void*, size_t, int);
extern "C" ssize_t __wrap_send(int fd, const void* data, size_t length, int flags) {
    if (throw_during_payload_send && length == 1) {
        throw_during_payload_send = false;
        ++payload_throw_count;
        throw std::runtime_error("injected payload write exception");
    }
    if (send_fault != IoFault::none) {
        const auto failure = send_fault;
        send_fault = IoFault::none;
        ++send_injections;
        errno = fault_errno(failure);
        return -1;
    }
    return __real_send(fd, data, length, flags);
}
extern "C" ssize_t __wrap_recv(int fd, void* data, size_t length, int flags) {
    if (recv_fault != IoFault::none) {
        const auto failure = recv_fault;
        recv_fault = IoFault::none;
        ++recv_injections;
        errno = fault_errno(failure);
        return -1;
    }
    const auto receiver_failure = receiver_recv_fault.exchange(IoFault::none);
    if (receiver_failure != IoFault::none) {
        receiver_recv_injections.fetch_add(1);
        errno = fault_errno(receiver_failure);
        return -1;
    }
    return __real_recv(fd, data, length, flags);
}

TEST_CASE("IPC send EINTR retries rather than losing the frame", "[process][fault-injection]") {
    SocketPair s;
    const Frame sent{Type::request, 77, ByteBuffer{std::byte{0x34}}};
    send_fault = IoFault::interrupted;
    send_injections = 0;
    const auto written = write_frame(s.fds[0], sent, Clock::now() + std::chrono::seconds(1));
    REQUIRE(send_injections == 1);
    REQUIRE(static_cast<bool>(written));
    Frame received{};
    REQUIRE(static_cast<bool>(read_frame(s.fds[1], received, 4096, Clock::now() + std::chrono::seconds(1))));
    REQUIRE(received.payload == sent.payload);
}

TEST_CASE("IPC recv EAGAIN retries rather than losing the frame", "[process][fault-injection]") {
    SocketPair s;
    const Frame sent{Type::response, 91, ByteBuffer{std::byte{0x41}}};
    REQUIRE(static_cast<bool>(write_frame(s.fds[0], sent, Clock::now() + std::chrono::seconds(1))));
    recv_fault = IoFault::would_block;
    recv_injections = 0;
    Frame received{};
    const auto status = read_frame(s.fds[1], received, 4096, Clock::now() + std::chrono::seconds(1));
    REQUIRE(recv_injections == 1);
    REQUIRE(static_cast<bool>(status));
    REQUIRE(received.id == sent.id);
    REQUIRE(received.payload == sent.payload);
}

TEST_CASE("IPC send EIO is a transport failure", "[process][fault-injection]") {
    SocketPair s;
    send_fault = IoFault::failed;
    send_injections = 0;
    const auto status = write_frame(s.fds[0], Frame{Type::request, 5, {}}, Clock::now() + std::chrono::seconds(1));
    REQUIRE(send_injections == 1);
    REQUIRE(status.code == ErrorCode::transport_error);
}

TEST_CASE("IPC recv EIO is a transport failure", "[process][fault-injection]") {
    SocketPair s;
    REQUIRE(static_cast<bool>(write_frame(s.fds[0], Frame{Type::response, 5, {}}, Clock::now() + std::chrono::seconds(1))));
    recv_fault = IoFault::failed;
    recv_injections = 0;
    Frame received{};
    const auto status = read_frame(s.fds[1], received, 4096, Clock::now() + std::chrono::seconds(1));
    REQUIRE(recv_injections == 1);
    REQUIRE(status.code == ErrorCode::transport_error);
}

// Process lifecycle error paths use the same test-only linker interception.
// All injected failures are one-shot and the real child is reaped even in the
// injected waitpid failure case, to avoid leaving a zombie in the test suite.
#include <Workers/process/process_worker.hpp>
#include <sys/wait.h>
#include <thread>
#include <system_error>
namespace {
thread_local bool inject_waitpid_reap_error = false;
thread_local unsigned waitpid_injections = 0;
Workers::process::ProcessSpec child_config(const char* mode) {
    Workers::process::ProcessSpec cfg; cfg.legacy_request_reply = true;
    cfg.executable = ECHO_CHILD_PATH;
    cfg.arguments = {mode};
    cfg.startup_timeout = std::chrono::milliseconds(1000);
    cfg.request_timeout = std::chrono::milliseconds(400);
    cfg.shutdown_timeout = std::chrono::milliseconds(30);
    return cfg;
}
}
extern "C" pid_t __real_waitpid(pid_t, int*, int);
extern "C" pid_t __wrap_waitpid(pid_t pid, int* status, int options) {
    const auto result = __real_waitpid(pid, status, options);
    if (inject_waitpid_reap_error && result == pid && pid > 0) {
        // The real terminal status was collected; simulate loss at this boundary.
        inject_waitpid_reap_error = false;
        ++waitpid_injections;
        errno = ECHILD;
        return -1;
    }
    return result;
}

TEST_CASE("Failed READY transport is classified as handshake failure", "[process][fault-injection][coverage]") {
    ProcessWorker worker(child_config("echo"));
    recv_fault = IoFault::failed;
    recv_injections = 0;
    const auto result = worker.start();
    REQUIRE(recv_injections == 1);
    REQUIRE(result.code == ErrorCode::handshake_failed);
    REQUIRE(worker.state() == State::failed);
}

TEST_CASE("Request transport error fails closed and reaps child", "[process][fault-injection][coverage]") {
    ProcessWorker worker(child_config("echo"));
    REQUIRE(static_cast<bool>(worker.start()));
    receiver_recv_injections.store(0);
    receiver_recv_fault.store(IoFault::failed);
    const ByteBuffer input{std::byte{0x6a}};
    const auto response = worker.request(input);
    receiver_recv_fault.store(IoFault::none);
    REQUIRE(receiver_recv_injections.load() == 1);
    REQUIRE(response.status.code == ErrorCode::transport_error);
    REQUIRE(worker.state() == State::killed);
    REQUIRE(response.id == 1);
}

// The production object's std::thread constructor calls the libstdc++
// _M_start_thread symbol. Test-only GNU ld wrapping injects a failure at that
// exact seam, without a production-only test hook. The opaque arguments are
// forwarded unchanged according to the Linux/GCC C++ ABI; this is deliberately
// limited to the GCC/Linux syscall fault-test executable.
namespace {
thread_local bool fail_receiver_thread_start = false;
thread_local unsigned receiver_thread_start_injections = 0;
}
extern "C" void __real__ZNSt6thread15_M_start_threadESt10unique_ptrINS_6_StateESt14default_deleteIS1_EEPFvvE(void*, void*, void*);
extern "C" void __wrap__ZNSt6thread15_M_start_threadESt10unique_ptrINS_6_StateESt14default_deleteIS1_EEPFvvE(void* self, void* state, void* init) {
    if (fail_receiver_thread_start) {
        fail_receiver_thread_start = false;
        ++receiver_thread_start_injections;
        throw std::system_error(std::make_error_code(std::errc::resource_unavailable_try_again));
    }
    __real__ZNSt6thread15_M_start_threadESt10unique_ptrINS_6_StateESt14default_deleteIS1_EEPFvvE(self, state, init);
}

// shutdown() has an exception-cleanup block on its closing brace in GCC gcov.
// A synthetic lock acquisition failure exercises that real unwind path while
// leaving all production locks and their semantics unchanged.
namespace {
thread_local bool fail_shutdown_mutex_lock = false;
thread_local unsigned mutex_lock_injections = 0;
}
extern "C" int __real_pthread_mutex_lock(pthread_mutex_t*);
extern "C" int __wrap_pthread_mutex_lock(pthread_mutex_t* mutex) {
    if (fail_shutdown_mutex_lock) {
        fail_shutdown_mutex_lock = false;
        ++mutex_lock_injections;
        return EDEADLK;
    }
    return __real_pthread_mutex_lock(mutex);
}
TEST_CASE("Shutdown lock failure unwinds local status cleanup", "[process][coverage]") {
    ProcessWorker worker(child_config("echo"));
    REQUIRE(static_cast<bool>(worker.start()));
    mutex_lock_injections = 0;
    fail_shutdown_mutex_lock = true;
    REQUIRE_THROWS_AS(worker.shutdown(), std::system_error);
    fail_shutdown_mutex_lock = false;
    REQUIRE(mutex_lock_injections == 1);
    // Destructor performs a normal shutdown after the injected lock failure.
}

TEST_CASE("Receiver thread creation failure fails closed and reaps child", "[process][coverage]") {
    ProcessWorker worker(child_config("echo"));
    receiver_thread_start_injections = 0;
    fail_receiver_thread_start = true;
    const auto result = worker.start();
    fail_receiver_thread_start = false;
    REQUIRE(receiver_thread_start_injections == 1);
    REQUIRE(result.code == ErrorCode::resource_limit);
    REQUIRE(worker.state() == State::failed);
}

TEST_CASE("Unexpected response correlation ID fails every pending request", "[process][coverage]") {
    ProcessWorker worker(child_config("unexpected-response-id"));
    REQUIRE(static_cast<bool>(worker.start()));
    const ByteBuffer input{std::byte{0x51}};
    const auto response = worker.request(input);
    REQUIRE(response.id == 1);
    REQUIRE(response.status.code == ErrorCode::protocol_error);
    REQUIRE(worker.state() == State::killed);
}

TEST_CASE("Request write failure fails closed and reaps child", "[process][coverage]") {
    ProcessWorker worker(child_config("echo"));
    REQUIRE(static_cast<bool>(worker.start()));
    send_injections = 0;
    send_fault = IoFault::failed;
    const ByteBuffer input{std::byte{0x52}};
    const auto response = worker.request(input);
    send_fault = IoFault::none;
    REQUIRE(send_injections == 1);
    REQUIRE(response.id == 1);
    REQUIRE(response.status.code == ErrorCode::transport_error);
    REQUIRE(worker.state() == State::killed);
}

TEST_CASE("Throwing during request write unwinds the request scope", "[process][coverage]") {
    ProcessWorker worker(child_config("echo"));
    REQUIRE(static_cast<bool>(worker.start()));
    // The frame header send completes; throw during the payload send so that
    // request() must destroy its local frame and pending shared_ptr on unwind.
    payload_throw_count = 0;
    throw_during_payload_send = true;
    const ByteBuffer input{std::byte{0x53}};
    REQUIRE_THROWS_AS(worker.request(input), std::runtime_error);
    throw_during_payload_send = false;
    REQUIRE(payload_throw_count == 1);
    // Force cleanup of a request left pending by the synthetic exception.
    (void)worker.shutdown();
}

TEST_CASE("Failed waitpid reap is reported as termination failure", "[process][fault-injection][coverage]") {
    ProcessWorker worker(child_config("ignore-shutdown"));
    REQUIRE(static_cast<bool>(worker.start()));
    inject_waitpid_reap_error = true;
    waitpid_injections = 0;
    const auto result = worker.shutdown();
    inject_waitpid_reap_error = false;
    REQUIRE(waitpid_injections == 1);
    REQUIRE(result.code == ErrorCode::termination_failed);
    REQUIRE(worker.state() == State::failed);
}

// The closing brace of write_frame() contains compiler-emitted EH cleanup
// instrumentation under GCC. This test explicitly exercises that unwind path.
TEST_CASE("IPC payload send exception unwinds without swallowing it", "[process][fault-injection][coverage]") {
    SocketPair s;
    const Frame f{Type::request, 42, ByteBuffer{std::byte{0x23}}};
    payload_throw_count = 0;
    throw_during_payload_send = true;
    REQUIRE_THROWS_AS(write_frame(s.fds[0], f, Clock::now() + std::chrono::seconds(1)), std::runtime_error);
    REQUIRE(payload_throw_count == 1);
    throw_during_payload_send = false;
}

// Slice 09: GNU ld wrapping at the actual static-library allocation seam.
// Faults are one-shot and thread-local. No allocator replacement in production,
// no global malloc exhaustion, and no allocation failure in Catch2 assertions.
#include <new>
#include <fcntl.h>
namespace {
thread_local std::size_t fail_allocation_size = 0;
thread_local bool fail_after_socketpair = false;
thread_local bool capture_socketpair = false;
thread_local int captured_sockets[2]{-1,-1};
thread_local unsigned allocation_injections = 0;
struct AllocationFault {
    explicit AllocationFault(std::size_t size) {
        allocation_injections = 0;
        fail_allocation_size = size;
    }
    ~AllocationFault() { fail_allocation_size = 0; fail_after_socketpair = false; capture_socketpair = false; }
};
constexpr std::size_t fault_payload_size = 8191;
}
extern "C" void* __real__Znwm(std::size_t);
extern "C" void* __wrap__Znwm(std::size_t size) {
    if ((fail_allocation_size != 0 && size == fail_allocation_size) ||
        (fail_after_socketpair && captured_sockets[0] >= 0)) {
        fail_allocation_size = 0;
        fail_after_socketpair = false;
        ++allocation_injections;
        throw std::bad_alloc{};
    }
    return __real__Znwm(size);
}
extern "C" int __real_socketpair(int, int, int, int[2]);
extern "C" int __wrap_socketpair(int domain, int type, int protocol, int fds[2]) {
    const int result = __real_socketpair(domain, type, protocol, fds);
    if (result == 0 && capture_socketpair) {
        captured_sockets[0] = fds[0];
        captured_sockets[1] = fds[1];
        capture_socketpair = false;
    }
    return result;
}

TEST_CASE("HARD09 partial request write exception retires the process before unwind", "[process][fault-injection][hardening]") {
    ProcessWorker worker(child_config("echo"));
    REQUIRE(worker.start());
    const ByteBuffer input{std::byte{0x53}};
    payload_throw_count = 0;
    throw_during_payload_send = true;
    bool threw = false;
    try { (void)worker.request(input); }
    catch (const std::runtime_error&) { threw = true; }
    throw_during_payload_send = false;
    REQUIRE(payload_throw_count == 1);
    REQUIRE(threw);
    REQUIRE(worker.state() == State::killed);
    REQUIRE(worker.exit().has_value());
    REQUIRE(worker.request(input).status.code == ErrorCode::worker_exited);
}

TEST_CASE("HARD09 startup allocation failure releases both socket descriptors", "[process][fault-injection][hardening]") {
    bool rejected = false, sockets_closed = false;
    State state = State::created;
    captured_sockets[0] = captured_sockets[1] = -1;
    {
        ProcessWorker worker(child_config("echo"));
        {
            AllocationFault fault{0};
            capture_socketpair = true;
            fail_after_socketpair = true;
            try { rejected = worker.start().code == ErrorCode::resource_limit; }
            catch (const std::bad_alloc&) { rejected = true; }
            capture_socketpair = false;
        }
        state = worker.state();
        const auto closed = [](int fd) {
            return fd >= 0 && ::fcntl(fd, F_GETFD) == -1 && errno == EBADF;
        };
        sockets_closed = closed(captured_sockets[0]) && closed(captured_sockets[1]);
    }
    // In the RED build the fds have not reached ProcessWorker ownership. Close
    // only the two recorded test sockets after worker destruction; do not leak
    // them into later tests. No new descriptors are opened in between.
    for (const int fd : captured_sockets) {
        if (fd >= 0 && ::fcntl(fd, F_GETFD) != -1) (void)::close(fd);
    }
    REQUIRE(allocation_injections == 1);
    REQUIRE(rejected);
    REQUIRE(sockets_closed);
    REQUIRE(state == State::failed);
}

TEST_CASE("HARD09 inbound frame allocation failure reports resource limit without escaping", "[process][fault-injection][hardening]") {
    SocketPair s;
    const Frame sent{Type::response, 17, ByteBuffer(fault_payload_size, std::byte{0x6a})};
    REQUIRE(write_frame(s.fds[0], sent, Clock::now()+std::chrono::seconds(1)));
    Frame inbound{};
    Status result;
    bool escaped = false;
    {
        AllocationFault fault{fault_payload_size};
        try { result = read_frame(s.fds[1], inbound, fault_payload_size, Clock::now()+std::chrono::seconds(1)); }
        catch (const std::bad_alloc&) { escaped = true; }
    }
    REQUIRE(allocation_injections == 1);
    REQUIRE_FALSE(escaped);
    REQUIRE(result.code == ErrorCode::resource_limit);
    REQUIRE(inbound.payload.empty());
}

TEST_CASE("HARD09 unsent request allocation failure never authorizes a ghost response ID", "[process][fault-injection][hardening]") {
    ProcessWorker worker(child_config("previous-response-id"));
    REQUIRE(worker.start());
    const ByteBuffer large(fault_payload_size, std::byte{0x61});
    bool threw = false;
    {
        AllocationFault fault{fault_payload_size};
        try { (void)worker.request(large); }
        catch (const std::bad_alloc&) { threw = true; }
    }
    REQUIRE(allocation_injections == 1);
    REQUIRE(threw);
    REQUIRE(worker.state() == State::running);
    // The failed request was never sent. Its ID must not be in the set of
    // pending replies, whether or not a future implementation skips its ID.
    const ByteBuffer small{std::byte{0x62}};
    const auto response = worker.request(small);
    REQUIRE(response.status.code == ErrorCode::protocol_error);
    REQUIRE(worker.state() == State::killed);
}

TEST_CASE("HARD09 pre-send allocation exception preserves a healthy echo stream", "[process][fault-injection][hardening]") {
    ProcessWorker worker(child_config("echo"));
    REQUIRE(worker.start());
    const ByteBuffer large(fault_payload_size, std::byte{0x61});
    bool threw = false;
    {
        AllocationFault fault{fault_payload_size};
        try { (void)worker.request(large); }
        catch (const std::bad_alloc&) { threw = true; }
    }
    REQUIRE(allocation_injections == 1);
    REQUIRE(threw);
    const ByteBuffer small{std::byte{0x62}};
    const auto response = worker.request(small);
    REQUIRE(response.status);
    REQUIRE(response.payload == small);
    REQUIRE(worker.state() == State::running);
    REQUIRE(worker.shutdown());
}

TEST_CASE("HARD09 oversized IPC frame is refused before payload allocation", "[process][fault-injection][hardening]") {
    SocketPair s;
    const Frame sent{Type::response, 17, ByteBuffer(fault_payload_size, std::byte{0x6a})};
    REQUIRE(write_frame(s.fds[0], sent, Clock::now()+std::chrono::seconds(1)));
    Frame inbound{};
    Status result;
    {
        AllocationFault fault{fault_payload_size};
        result = read_frame(s.fds[1], inbound, fault_payload_size-1, Clock::now()+std::chrono::seconds(1));
    }
    REQUIRE(allocation_injections == 0);
    REQUIRE(result.code == ErrorCode::resource_limit);
    REQUIRE(inbound.payload.empty());
}
