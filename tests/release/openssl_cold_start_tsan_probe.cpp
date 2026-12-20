// Diagnostic only. No Workers headers or linkage; one fresh process per trial.
#include <openssl/ssl.h>
#include <openssl/pem.h>
#include <openssl/x509v3.h>
#include <openssl/rand.h>
#include <openssl/err.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>
#include <signal.h>
#include <array>
#include <barrier>
#include <future>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {
void require(bool ok, const char* message) {
    if (!ok) { ERR_print_errors_fp(stderr); throw std::runtime_error(message); }
}
struct Fd {
    int fd;
    explicit Fd(int value) : fd(value) { require(fd >= 0, "socket failed"); }
    ~Fd() { ::close(fd); }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
};
struct TcpPair {
    Fd listener{::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0)};
    Fd client{::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0)};
    Fd server{connect_pair()};
    int connect_pair() {
        sockaddr_in a{}; a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        require(::bind(listener.fd, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0, "bind failed");
        require(::listen(listener.fd, 1) == 0, "listen failed");
        socklen_t len = sizeof(a);
        require(::getsockname(listener.fd, reinterpret_cast<sockaddr*>(&a), &len) == 0, "getsockname failed");
        require(::connect(client.fd, reinterpret_cast<sockaddr*>(&a), len) == 0, "connect failed");
        return ::accept4(listener.fd, nullptr, nullptr, SOCK_CLOEXEC);
    }
    TcpPair() {
        const timeval timeout{3, 0};
        for (int fd : {client.fd, server.fd}) {
            require(::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) == 0, "recv timeout failed");
            require(::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) == 0, "send timeout failed");
        }
    }
};
using Ctx = std::unique_ptr<SSL_CTX, decltype(&SSL_CTX_free)>;
using Ssl = std::unique_ptr<SSL, decltype(&SSL_free)>;
using Bio = std::unique_ptr<BIO, decltype(&BIO_free)>;
using Cert = std::unique_ptr<X509, decltype(&X509_free)>;
using Crl = std::unique_ptr<X509_CRL, decltype(&X509_CRL_free)>;
void endpoint(int fd, bool server, const std::string& fixtures, bool handshake) {
    // Same cold context creation and credential-loading sequence as Workers.
    Ctx ctx(SSL_CTX_new(TLS_method()), SSL_CTX_free);
    require(bool(ctx), "SSL_CTX_new failed");
    require(SSL_CTX_set_min_proto_version(ctx.get(), TLS1_3_VERSION) == 1 &&
            SSL_CTX_set_max_proto_version(ctx.get(), TLS1_3_VERSION) == 1, "TLS version failed");
    SSL_CTX_set_verify(ctx.get(), SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT, nullptr);
    SSL_CTX_set_session_cache_mode(ctx.get(), SSL_SESS_CACHE_OFF);
    SSL_CTX_set_options(ctx.get(), SSL_OP_NO_TICKET);
    require(SSL_CTX_set_num_tickets(ctx.get(), 0) == 1 && SSL_CTX_set_max_early_data(ctx.get(), 0) == 1, "TLS options failed");
    SSL_CTX_set_default_passwd_cb(ctx.get(), [](char*, int, int, void*) { return 0; });
    const auto pem = [&](const char* name) { return fixtures + "/" + name + ".pem"; };
    Bio anchor_file(BIO_new_file(pem("workers-test-root").c_str(), "r"), BIO_free);
    require(bool(anchor_file), "anchor open failed");
    Cert anchor(PEM_read_bio_X509(anchor_file.get(), nullptr, nullptr, nullptr), X509_free);
    auto* store = SSL_CTX_get_cert_store(ctx.get());
    require(anchor && X509_check_ca(anchor.get()) > 0 && X509_STORE_add_cert(store, anchor.get()) == 1, "anchor failed");
    Bio crl_file(BIO_new_file(pem("root.crl").c_str(), "r"), BIO_free);
    require(bool(crl_file), "CRL open failed");
    Crl crl(PEM_read_bio_X509_CRL(crl_file.get(), nullptr, nullptr, nullptr), X509_CRL_free);
    require(crl && X509_STORE_add_crl(store, crl.get()) == 1 &&
            X509_STORE_set_flags(store, X509_V_FLAG_CRL_CHECK | X509_V_FLAG_CRL_CHECK_ALL) == 1, "CRL failed");
    require(SSL_CTX_use_certificate_chain_file(ctx.get(), pem(server ? "server" : "client").c_str()) == 1 &&
            SSL_CTX_use_PrivateKey_file(ctx.get(), pem(server ? "server.key" : "client.key").c_str(), SSL_FILETYPE_PEM) == 1 &&
            SSL_CTX_check_private_key(ctx.get()) == 1, "credential failed");
    if (!handshake) return;
    Ssl ssl(SSL_new(ctx.get()), SSL_free);
    require(ssl && SSL_set_fd(ssl.get(), fd) == 1, "SSL setup failed");
    require((server ? SSL_accept(ssl.get()) : SSL_connect(ssl.get())) == 1, "handshake failed");
    require(SSL_get_verify_result(ssl.get()) == X509_V_OK, "peer verify failed");
    Cert peer(SSL_get1_peer_certificate(ssl.get()), X509_free);
    require(peer && X509_check_host(peer.get(), server ? "client.example.test" : "server.example.test", 0,
            X509_CHECK_FLAG_NEVER_CHECK_SUBJECT | X509_CHECK_FLAG_NO_WILDCARDS, nullptr) == 1, "peer SAN failed");
    std::array<unsigned char, 32> fingerprint{}, incarnation{};
    unsigned int size = 0;
    require(X509_digest(anchor.get(), EVP_sha256(), fingerprint.data(), &size) == 1 &&
            size == fingerprint.size() && RAND_bytes(incarnation.data(), incarnation.size()) == 1, "digest/RAND failed");
}
}
int main(int argc, char** argv) {
    if (argc != 3 || (std::string_view(argv[1]) != "context" && std::string_view(argv[1]) != "handshake")) return 2;
    try {
        // Test-process-only signal disposition; no production changes.
        require(::signal(SIGPIPE, SIG_IGN) != SIG_ERR, "signal failed");
        TcpPair pair;
        const bool handshake = std::string_view(argv[1]) == "handshake";
        const std::string fixtures = argv[2];
        std::barrier start(2);
        auto peer = std::async(std::launch::async, [&] { start.arrive_and_wait(); endpoint(pair.client.fd, false, fixtures, handshake); });
        start.arrive_and_wait();
        endpoint(pair.server.fd, true, fixtures, handshake);
        peer.get();
        std::cout << "PASS openssl-" << argv[1] << '\n';
        return 0;
    } catch (const std::exception& e) { std::cerr << "FAIL: " << e.what() << '\n'; return 1; }
}
