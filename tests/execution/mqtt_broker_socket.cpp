// Test-only loopback port selection and readiness; no MQTT implementation.
#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>
#include <charconv>
#include <iostream>
#include <string_view>
int main(int argc, char** argv) {
    if (argc != 1 && argc != 2) return 2;
    unsigned port = 0;
    if (argc == 2) {
        std::string_view text(argv[1]);
        auto [end, ec] = std::from_chars(text.data(), text.data()+text.size(), port);
        if (ec != std::errc{} || end != text.data()+text.size() || port == 0 || port > 65535) return 2;
    }
    const int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return 1;
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons(static_cast<unsigned short>(port));
    int rc = 1;
    if (argc == 1) {
        socklen_t size = sizeof(address);
        if (bind(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0 &&
            getsockname(fd, reinterpret_cast<sockaddr*>(&address), &size) == 0) {
            std::cout << ntohs(address.sin_port) << '\n'; rc = 0;
        }
    } else if (connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0) rc = 0;
    close(fd);
    return rc;
}
