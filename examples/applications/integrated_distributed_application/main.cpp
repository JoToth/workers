#include <Workers/runtime/tls_authenticated_channel.hpp>
#include <Workers/process/process_worker.hpp>
#include <Workers/runtime/process_message_admission.hpp>
#include <Workers/runtime/process_pool_supervisor.hpp>
#include <span>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <limits>
#include <set>
#include <thread>
#include <sys/wait.h>
#include <algorithm>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>
#include <future>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <array>
#include <utility>
#include <memory>
#include <vector>
namespace {
using namespace Workers::runtime;
struct Fd {
    explicit Fd(int fd) : value(fd) { if (fd < 0) throw std::runtime_error("socket operation failed"); }
    ~Fd() { ::close(value); }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    const int value;
};
void check(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
struct TcpPair {
    Fd listener{::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0)};
    Fd client{::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0)};
    Fd server{connect_pair()};
    int connect_pair() {
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        check(::bind(listener.value, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0, "bind failed");
        check(::listen(listener.value, 1) == 0, "listen failed");
        socklen_t len = sizeof(address);
        check(::getsockname(listener.value, reinterpret_cast<sockaddr*>(&address), &len) == 0, "getsockname failed");
        check(::connect(client.value, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0, "connect failed");
        return ::accept4(listener.value, nullptr, nullptr, SOCK_CLOEXEC);
    }
};
TlsChannelOptions options(const std::string& dir, bool server) {
    const std::string local = server ? "server" : "client";
    return {dir + "/workers-test-root.pem", dir + "/" + local + ".pem",
            dir + "/" + local + ".key.pem", server ? "client.example.test" : "server.example.test", {}};
}
using Workers::Queue::Message;

// Keep the socket aliases alive, but perform I/O only through the channels.
struct Channels {
    TcpPair sockets;
    std::unique_ptr<TlsAuthenticatedChannel> client, server;
    Channels(const TlsChannelOptions& client_options, const TlsChannelOptions& server_options) {
        auto incoming = std::async(std::launch::async, [&] {
            return TlsAuthenticatedChannel::authenticate(sockets.server.value, TlsChannelRole::server, server_options);
        });
        client = TlsAuthenticatedChannel::authenticate(sockets.client.value, TlsChannelRole::client, client_options);
        server = incoming.get();
    }
    explicit Channels(const std::string& dir) : Channels(options(dir, false), options(dir, true)) {}
    void verify() const {
        check(client && server, "mutual TLS authentication failed");
        const auto& c = client->identity();
        const auto& s = server->identity();
        check(c.peer == "server.example.test" && s.peer == "client.example.test", "unexpected peer identity");
        check(!c.trust_root.empty() && c.trust_root == s.trust_root, "trust anchor mismatch");
        check(!c.session.empty() && !s.session.empty() && c.session != s.session, "invalid session identity");
    }
};
struct LogicalPeer {
    DomainTree tree;
    const DomainHandle sender = tree.create_child(tree.root(), CapabilitySet::of({Capability::message_send})).value();
    const WorkerHandle worker = tree.attach_worker(sender).value();
    const DomainHandle target = tree.create_child(tree.root(), CapabilitySet::of({Capability::message_receive})).value();
    static constexpr std::uint32_t code = 42;
    const MessageIdentity identity{sender, worker};
    const std::vector<MessageRoute> routes{{sender, target}};
};
// Only the explicitly configured authenticated peer maps to this logical worker.
std::unique_ptr<TlsAuthenticatedChannel> bind_peer(Channels& channels, const LogicalPeer& peer) {
    channels.verify();
    check(channels.server->identity().peer == "client.example.test" &&
          peer.tree.owns_worker(peer.sender, peer.worker), "peer mapping failed");
    return std::move(channels.server);
}
struct Routed {
    LogicalPeer peer;
    Channels channels;
    TlsSessionSource source;
    MultinodeMessageAdmission adapter;
    explicit Routed(const std::string& dir)
        : channels(dir), source(bind_peer(channels, peer), peer.identity, peer.code, peer.target),
          adapter(peer.tree, source, source.identity(), peer.identity, peer.routes) {}
    void send(std::uint64_t seq, const Message& msg) {
        check(channels.client->send(seq, peer.code, msg), "TLS send failed");
    }
    void live() const {
        check(!source.failed() && !channels.client->failed(), "unexpected terminal TLS failure");
    }
};
void verify_message(const Message& actual, const Message& expected) {
    check(actual.topic == expected.topic && actual.body == expected.body, "binary message mismatch");
}
// Existing supported single-job path is the positive RED control. The
// admission callback captures the request; IPC runs after the callback returns.
int baseline(const std::string& dir, const char* executable) {
    Routed r(dir);
    Workers::process::ProcessSpec spec; spec.legacy_request_reply = true;
    spec.executable = executable;
    spec.max_frame_size = 4096;
    Workers::process::ProcessWorker worker(std::move(spec));
    check(bool(worker.start()), "control child startup failed");
    const Message sent{"echo", {0, 17, 255, 0}};
    r.send(1, sent);
    unsigned admitted = 0;
    Message received;
    check(r.adapter.try_dispatch(r.peer.target, [&](const Message& actual) {
        verify_message(actual, sent);
        received = actual;
        ++admitted;
    }) && admitted == 1, "control TLS admission failed");
    const auto request = std::as_bytes(std::span(received.body));
    const auto response = worker.request(request);
    const bool echoed = response.status && response.id != 0 &&
        std::ranges::equal(response.payload, request);
    check(echoed, "control child response mismatch");
    r.live();
    const bool stopped = bool(worker.shutdown());
    check(stopped, "control child shutdown failed");
    std::cout << "mutual_tls=1 admitted=" << admitted << " ipc_echo_verified=" << echoed
              << " child_stopped=" << stopped << '\n';
    return 0;
}
using namespace Workers::process;
using namespace Workers::runtime;
using namespace std::chrono_literals;
constexpr std::size_t slot_count = 2;
constexpr unsigned job_count = 6;
constexpr unsigned probe_job = 13; // identity probe, not part of workload
constexpr auto observation_limit = 5s;
using Binding = ProcessPoolMessageAdmission;
using Handle = ProcessPool::SlotHandle;
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
void require_status(const Status& status, const char* operation) {
    if (!status) throw std::runtime_error(std::string(operation) + ": " + status.diagnostic);
}
std::vector<ProcessSpec> specs(const char* executable) {
    std::vector<ProcessSpec> result;
    for (std::size_t i = 0; i < slot_count; ++i) {
        ProcessSpec spec; spec.legacy_request_reply = true;
        spec.executable = executable;
        spec.arguments = {std::to_string(i + 1)};
        spec.startup_timeout = spec.request_timeout = spec.shutdown_timeout = 2s;
        spec.max_frame_size = 4096;
        result.push_back(std::move(spec));
    }
    return result;
}
struct Reply { unsigned job{}, square{}; pid_t pid{}; };
struct Farm {
    DomainTree& tree;
    DomainHandle target = tree.create_child(tree.root(), CapabilitySet::of({Capability::message_receive})).value();
    std::array<MessageIdentity, slot_count> identities{make_sender(), make_sender()};
    std::unique_ptr<ProcessPool> pool;
    std::array<std::unique_ptr<Binding>, slot_count> bindings;
    std::array<Handle, slot_count> handles{};
    std::array<pid_t, slot_count> pids{};
    MessageIdentity make_sender() {
        auto domain = tree.create_child(tree.root(), CapabilitySet::of({Capability::message_send})).value();
        return {domain, tree.attach_worker(domain).value()};
    }
    Farm(DomainTree& domain_tree, const char* executable)
        : tree(domain_tree), pool(std::make_unique<ProcessPool>(specs(executable))) {
        require_status(pool->start(), "pool start");
        std::set<pid_t> distinct;
        for (std::size_t i = 0; i < slot_count; ++i) {
            handles[i] = pool->slot_handle(i).value();
            bindings[i] = bind(i);
            pids[i] = request(*bindings[i], i, probe_job).pid;
            require(distinct.insert(pids[i]).second, "slots must have distinct child PIDs");
            require_live_child(pids[i]);
        }
    }
    static void require_live_child(pid_t pid) {
        // Observe without stealing a child's exit record from ProcessWorker.
        siginfo_t info{};
        require(::waitid(P_PID, static_cast<id_t>(pid), &info, WEXITED | WNOHANG | WNOWAIT) == 0 &&
                info.si_pid == 0, "expected live owned child");
    }
    bool verify_new_pid(pid_t pid) {
        require_live_child(pid);
        for (auto original : pids) if (pid == original) return false;
        return true;
    }
    std::unique_ptr<Binding> bind(std::size_t i) {
        return std::make_unique<Binding>(tree, *pool, i, identities[i],
            static_cast<std::uint8_t>(i + 1), std::vector<MessageRoute>{{identities[i].domain, target}});
    }
    Reply request(const Binding& binding, std::size_t i, unsigned job) {
        const std::array command{std::byte(job)};
        Reply reply{};
        unsigned callbacks = 0;
        const bool delivered = binding.request_and_deliver(target, "square", command,
            [&](const MessageIdentity& sender, const Workers::Queue::Message& message) {
                ++callbacks;
                require(sender.domain == identities[i].domain && sender.worker == identities[i].worker,
                        "incorrect logical sender");
                const auto& b = message.body;
                require(message.topic == "square" && b.size() == 8 && b[0] == i + 1,
                        "incorrect child reply attribution or envelope");
                reply.job = b[1];
                reply.square = unsigned(b[2]) | (unsigned(b[3]) << 8);
                std::uint32_t pid = 0;
                for (unsigned n = 0; n < 4; ++n) pid |= std::uint32_t(b[4 + n]) << (8 * n);
                require(pid > 0 && pid <= static_cast<std::uint32_t>(std::numeric_limits<pid_t>::max()) &&
                        pid != static_cast<std::uint32_t>(::getpid()), "invalid child PID");
                reply.pid = static_cast<pid_t>(pid);
            });
        require(delivered && callbacks == 1 && reply.job == job && reply.square == job * job,
                "missing, duplicate or incorrect square response");
        return reply;
    }
    bool denied(const Binding& binding, unsigned job, unsigned& callbacks) {
        const std::array command{std::byte(job)};
        return !binding.request_and_deliver(target, "square", command,
            [&](const MessageIdentity&, const Workers::Queue::Message&) { ++callbacks; });
    }
    bool crash(const Binding& binding, Handle handle) {
        unsigned callbacks = 0;
        require(denied(binding, 0, callbacks) && callbacks == 0, "self-exit command unexpectedly delivered");
        const auto deadline = std::chrono::steady_clock::now() + observation_limit;
        do {
            if (auto death = pool->unexpected_exit(handle)) {
                require(death->kind == ExitKind::exited && death->exit_code == 7, "unexpected child exit reason");
                return true;
            }
            std::this_thread::sleep_for(5ms);
        } while (std::chrono::steady_clock::now() < deadline);
        throw std::runtime_error("child exit observation timed out");
    }
    bool healthy_preserved() {
        for (std::size_t i = 1; i < slot_count; ++i)
            if (!pool->is_current(handles[i]) || request(*bindings[i], i, 2).pid != pids[i]) return false;
        return true;
    }
    Handle replacement(Handle old) {
        const auto fresh = pool->slot_handle(old.slot_index).value();
        require(!pool->is_current(old) && fresh.generation != old.generation && pool->is_current(fresh),
                "missing replacement generation");
        return fresh;
    }
    void stop() { require_status(pool->shutdown(), "pool shutdown"); }
};

Message job_message(unsigned job) {
    check(job >= 1 && job <= job_count, "invalid job");
    return {"square", {static_cast<std::uint8_t>(job)}};
}
unsigned decoded_job(const Message& msg) {
    check(msg.topic == "square" && msg.body.size() == 1 && msg.body[0] >= 1 &&
          msg.body[0] <= job_count, "invalid admitted job");
    return msg.body[0];
}
Message admit_job(Routed& r, std::uint64_t seq, unsigned job) {
    const auto sent = job_message(job);
    r.send(seq, sent);
    Message received;
    unsigned callbacks = 0;
    check(r.adapter.try_dispatch(r.peer.target, [&](const Message& actual) {
        verify_message(actual, sent);
        received = actual;
        ++callbacks;
    }) && callbacks == 1, "authenticated job admission failed");
    r.live();
    return received;
}
int workload(const std::string& dir, const char* executable) {
    Routed r(dir);
    Farm farm(r.peer.tree, executable);
    std::set<unsigned> completed;
    std::set<std::size_t> used;
    unsigned sent = 0, admitted = 0, checksum = 0, verified = 0;
    for (unsigned job = 1; job <= job_count; ++job) {
        const auto received = admit_job(r, job, job);
        ++sent;
        ++admitted;
        const auto slot = (job - 1) % slot_count;
        const auto reply = farm.request(*farm.bindings[slot], slot, decoded_job(received));
        check(reply.pid == farm.pids[slot] && farm.pool->is_current(farm.handles[slot]), "unexpected slot lifetime");
        check(completed.insert(reply.job).second, "duplicate job result");
        used.insert(slot);
        checksum += reply.square;
        ++verified;
    }
    check(completed.size() == job_count && used.size() == slot_count && checksum == 91, "workload totals mismatch");
    farm.stop();
    std::cout << "jobs_sent=" << sent << " jobs_admitted=" << admitted << " jobs_completed=" << completed.size()
              << " checksum=" << checksum << " slots_used=" << used.size() << " results_verified=" << verified << '\n';
    return 0;
}
int recovery(const std::string& dir, const char* executable) {
    Routed r(dir);
    Farm farm(r.peer.tree, executable);
    Supervisor supervisor;
    const auto monitor_worker = supervisor.attach_worker(supervisor.root()).value();
    check(supervisor.start_worker(monitor_worker), "logical monitor start failed");
    ProcessPoolSupervisor monitor(supervisor, monitor_worker, *farm.pool);
    const unsigned crashes = farm.crash(*farm.bindings[0], farm.handles[0]);
    require_status(monitor.start(), "periodic supervisor start");
    const auto deadline = std::chrono::steady_clock::now() + observation_limit;
    while (farm.pool->is_current(farm.handles[0]) && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(5ms);
    const auto fresh = farm.replacement(farm.handles[0]);
    const unsigned replacements = fresh.generation != farm.handles[0].generation;
    unsigned callbacks = 0;
    const bool stale_rejected = farm.denied(*farm.bindings[0], 3, callbacks) && callbacks == 0;
    const bool sibling = farm.healthy_preserved();
    auto rebound = farm.bind(0);
    const auto job = admit_job(r, 1, 3);
    const auto reply = farm.request(*rebound, 0, decoded_job(job));
    const bool recovered = farm.verify_new_pid(reply.pid) && farm.pool->is_current(fresh);
    check(stale_rejected && sibling && recovered, "recovery verification failed");
    require_status(monitor.stop(), "periodic supervisor stop");
    check(supervisor.stop_worker(monitor_worker), "logical monitor stop failed");
    farm.stop();
    std::cout << "crashes=" << crashes << " replacements=" << replacements << " stale_rejected=" << stale_rejected
              << " sibling_preserved=" << sibling << " recovered_jobs=" << recovered << " results_verified=" << recovered << '\n';
    return 0;
}
int revoked_work(const std::string& dir, const char* executable) {
    Routed r(dir);
    Farm farm(r.peer.tree, executable);
    MessageAdmissionQueue queue(r.peer.tree, r.peer.routes);
    unsigned enqueued = 0, completed = 0, ipc_requests = 0, callbacks = 0;
    for (unsigned i = 1; i <= 2; ++i) {
        r.send(i, job_message(i));
        check(r.adapter.try_enqueue(r.peer.target, queue), "authenticated enqueue failed");
        ++enqueued;
    }
    Message captured;
    const auto first = queue.try_dispatch([&](const QueuedMessageMetadata& meta, const Message& msg) {
        ++callbacks;
        check(meta.sender.domain == r.peer.sender && meta.sender.worker == r.peer.worker &&
              meta.target == r.peer.target && !meta.broker, "queued identity mismatch");
        verify_message(msg, job_message(1));
        captured = msg;
    });
    check(first == QueueDispatchResult::delivered && callbacks == 1, "first queue dispatch failed");
    ++ipc_requests;
    const auto reply = farm.request(*farm.bindings[0], 0, decoded_job(captured));
    check(reply.pid == farm.pids[0] && farm.pool->is_current(farm.handles[0]), "unexpected slot lifetime");
    ++completed;
    check(r.peer.tree.revoke_capability(r.peer.sender, Capability::message_send), "revocation failed");
    const auto unexpected = [&](const QueuedMessageMetadata&, const Message&) { ++callbacks; };
    const bool pending_denied = queue.try_dispatch(unexpected) == QueueDispatchResult::rejected;
    r.send(3, job_message(3));
    const bool new_denied = !r.adapter.try_enqueue(r.peer.target, queue);
    const bool empty = queue.try_dispatch(unexpected) == QueueDispatchResult::empty;
    check(pending_denied && new_denied && empty && callbacks == 1 && ipc_requests == 1, "revoked work accepted");
    r.live();
    farm.stop();
    std::cout << "enqueued=" << enqueued << " completed=" << completed << " revoked_pending_denied=" << pending_denied
              << " new_job_denied=" << new_denied << " ipc_requests=" << ipc_requests << " queue_empty=" << empty << '\n';
    return 0;
}
int shutdown_rejection(const std::string& dir, const char* executable) {
    Routed r(dir);
    Farm farm(r.peer.tree, executable);
    farm.stop();
    check(r.peer.tree.stop_subtree(r.peer.sender), "ingress stop failed");
    unsigned stopped = 0, invalidated = 0, reaped = 0, stale_callbacks = 0;
    for (std::size_t i = 0; i < slot_count; ++i) {
        siginfo_t info{};
        errno = 0;
        const int rc = ::waitid(P_PID, static_cast<id_t>(farm.pids[i]), &info, WEXITED | WNOHANG | WNOWAIT);
        if (rc == -1 && errno == ECHILD) { ++reaped; ++stopped; }
        if (!farm.pool->is_current(farm.handles[i]) && !farm.pool->slot_handle(i)) ++invalidated;
        check(farm.denied(*farm.bindings[i], 3, stale_callbacks), "stale binding accepted");
    }
    check(stopped == slot_count && invalidated == slot_count && reaped == slot_count && stale_callbacks == 0,
          "shutdown verification failed");
    r.send(1, job_message(1));
    unsigned callbacks = 0, ipc_requests = 0;
    Message captured;
    const bool accepted = r.adapter.try_dispatch(r.peer.target, [&](const Message& msg) {
        ++callbacks;
        captured = msg;
    });
    if (accepted) {
        ++ipc_requests;
        (void)farm.denied(*farm.bindings[0], decoded_job(captured), callbacks);
    }
    const bool denied = !accepted;
    check(denied && callbacks == 0 && ipc_requests == 0, "post-shutdown job admitted");
    r.live();
    std::cout << "slots_stopped=" << stopped << " handles_invalidated=" << invalidated << " jobs_denied=" << denied
              << " ipc_requests=" << ipc_requests << " callbacks=" << callbacks << " children_reaped=" << reaped << '\n';
    return 0;
}
int usage() {
    std::cerr << "Usage: integrated_distributed_application <test-credential-directory> <child-executable> [--workload | --recover | --revoke | --shutdown]\n";
    return 2;
}
}
int main(int argc, char** argv) {
    if (argc < 3 || argc > 4 || std::string_view(argv[1]).empty() || std::string_view(argv[2]).empty() ||
        std::string_view(argv[1]).starts_with("--") || std::string_view(argv[2]).starts_with("--")) return usage();
    try {
        if (argc == 3) return baseline(argv[1], argv[2]);
        const std::string_view mode = argv[3];
        if (mode == "--workload") return workload(argv[1], argv[2]);
        if (mode == "--recover") return recovery(argv[1], argv[2]);
        if (mode == "--revoke") return revoked_work(argv[1], argv[2]);
        if (mode == "--shutdown") return shutdown_rejection(argv[1], argv[2]);
        return usage();
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
