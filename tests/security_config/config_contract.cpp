#include <Workers/process/process_worker.hpp>
#include <Workers/runtime/linux_isolation.hpp>
#include <Workers/runtime/tls_authenticated_channel.hpp>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <fcntl.h>
#include <unistd.h>
#include <chrono>
#include <filesystem>
#include <future>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

using namespace Workers::process;
using namespace Workers::runtime;
using namespace std::chrono_literals;
namespace {
void require(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
std::string ambiguous(std::string prefix) { prefix.push_back('\0'); return prefix + "not-the-configured-value"; }
struct Fd {
    int fd;
    explicit Fd(int value) : fd(value) { require(fd >= 0, "socket creation failed"); }
    ~Fd() { ::close(fd); }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
};
struct TcpPair {
    Fd listener{::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0)};
    Fd client{::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0)};
    Fd server{connect_pair()};
    int connect_pair() {
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        require(::bind(listener.fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0, "bind failed");
        require(::listen(listener.fd, 1) == 0, "listen failed");
        socklen_t len = sizeof(address);
        require(::getsockname(listener.fd, reinterpret_cast<sockaddr*>(&address), &len) == 0, "getsockname failed");
        require(::connect(client.fd, reinterpret_cast<sockaddr*>(&address), len) == 0, "connect failed");
        return ::accept4(listener.fd, nullptr, nullptr, SOCK_CLOEXEC);
    }
};
void process_case(std::string_view name, const std::string& echo) {
    ProcessSpec spec; spec.legacy_request_reply = true;
    spec.executable = echo;
    spec.arguments = {"echo"};
    spec.working_directory = std::filesystem::path(echo).parent_path();
    spec.startup_timeout = 2s;
    spec.request_timeout = 2s;
    spec.shutdown_timeout = 1s;
    if (name == "process-executable") spec.executable = ambiguous(echo);
    else if (name == "process-argument") spec.arguments = {ambiguous("echo")};
    else if (name == "process-directory") spec.working_directory = ambiguous(spec.working_directory->string());
    else if (name == "process-environment") spec.environment = {ambiguous("WORKERS_TEST=valid")};
    ProcessWorker worker(spec);
    const auto started = worker.start();
    if (name == "process-binary-control") {
        require(static_cast<bool>(started), "valid process failed to start");
        const ByteBuffer data{std::byte{0},std::byte{0xff},std::byte{0},std::byte{1}};
        const auto response = worker.request(data);
        require(static_cast<bool>(response.status) && response.payload == data, "binary payload was not preserved");
        require(static_cast<bool>(worker.shutdown()), "valid process did not shut down");
        return;
    }
    if (started) (void)worker.shutdown();
    require(started.code == ErrorCode::invalid_configuration, "ambiguous process configuration did not return invalid_configuration");
    require(worker.state() == State::failed && !worker.exit(), "invalid configuration spawned a child");
}
void tls_case(std::string_view name, const std::string& fixtures) {
    const auto pem = [&](std::string file) { return fixtures + "/" + file + ".pem"; };
    TlsChannelOptions client{pem("workers-test-root"),pem("client"),pem("client.key"),"server.example.test",pem("root.crl")};
    TlsChannelOptions server{pem("workers-test-root"),pem("server"),pem("server.key"),"client.example.test",pem("root.crl")};
    client.handshake_timeout = server.handshake_timeout = 1s;
    if (name == "tls-anchor") server.trust_anchor_pem = ambiguous(server.trust_anchor_pem);
    else if (name == "tls-certificate") server.certificate_chain_pem = ambiguous(server.certificate_chain_pem);
    else if (name == "tls-key") server.private_key_pem = ambiguous(server.private_key_pem);
    else if (name == "tls-crl") server.crl_pem = ambiguous(server.crl_pem);
    TcpPair sockets;
    const int flags = ::fcntl(sockets.server.fd, F_GETFL);
    require(flags >= 0, "cannot inspect socket flags");
    // Real mutual authentication: an accepted malformed path is not a mock.
    auto peer = std::async(std::launch::async, [&] {
        return TlsAuthenticatedChannel::authenticate(sockets.client.fd, TlsChannelRole::client, client);
    });
    auto accepted = TlsAuthenticatedChannel::authenticate(sockets.server.fd, TlsChannelRole::server, server);
    auto outgoing = peer.get();
    if (name == "tls-valid-control") {
        require(accepted && outgoing, "valid mutual authentication/CRL control failed");
        require(accepted->identity().peer == "client.example.test", "wrong authenticated principal");
        return;
    }
    require(!accepted, "ambiguous TLS credential path authenticated a peer");
    require(::fcntl(sockets.server.fd, F_GETFL) == flags, "invalid local TLS configuration mutated socket flags");
}
void isolation_case(std::string_view name) {
    Supervisor supervisor;
    LinuxIsolation isolation(supervisor);
    const auto root = supervisor.root();
    const auto child = supervisor.create_domain(root, CapabilitySet::of({Capability::create_domain}));
    require(child && supervisor.start_domain(*child), "logical domain fixture failed");
    IsolationPolicy policy;
    policy.require(IsolationRequirement::close_inherited_fds);
    if (name == "isolation-policy-validate" || name == "isolation-policy-register") {
        policy.forbid_host_path(ambiguous("/tmp/workers-secret") + "/file");
        if (name == "isolation-policy-validate")
            require(isolation.validate(root, *child, policy) == PolicyDecision::denied, "ambiguous host path passed policy validation");
        else require(!isolation.set_policy(*child, policy), "ambiguous host path was registered");
        return;
    }
    if (name == "isolation-private-root") {
        policy.set_private_root(ambiguous("/tmp/root"));
        require(isolation.validate(root, *child, policy) == PolicyDecision::denied, "ambiguous private root passed policy validation");
        return;
    }
    std::string executable = "/bin/true";
    std::vector<std::string> arguments;
    if (name == "isolation-executable") executable = ambiguous(executable);
    if (name == "isolation-argument") arguments.push_back(ambiguous("arg"));
    // A one-shot pre-spawn fault proves the malformed request did not reach
    // setup. No namespace or delegated cgroup is needed for this preflight test.
    isolation.fail_next_setup_after(1);
    const auto result = isolation.launch(*child, policy, executable, arguments);
    if (name == "isolation-fault-control") {
        require(result.status == LaunchStatus::setup_failed && !result.child_pid, "valid request did not reach the fault sentinel");
        return;
    }
    require(result.status == LaunchStatus::denied && !result.child_pid && result.enforced_restrictions.empty(), "ambiguous launch reached setup instead of denial");
    require(!isolation.has_kernel_attestation(*child), "denied request published attestation");
    const auto next = isolation.launch(*child, policy, "/bin/true", {});
    require(next.status == LaunchStatus::setup_failed && !next.child_pid, "denied launch consumed the one-shot setup fault");
}
} // namespace
int main(int argc, char** argv) {
    if (argc != 4) return 2;
    const std::string_view name = argv[1];
    try {
        if (name.starts_with("process-")) process_case(name, argv[2]);
        else if (name.starts_with("tls-")) tls_case(name, argv[3]);
        else if (name.starts_with("isolation-")) isolation_case(name);
        else return 2;
        std::cout << "PASS " << name << '\n';
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "FAIL " << name << ": " << e.what() << '\n';
        return 1;
    }
}
