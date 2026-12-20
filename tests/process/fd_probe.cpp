#include <Workers/process/process_worker.hpp>
#include <cerrno>
#include <chrono>
#include <fcntl.h>
#include <string_view>
#include <unistd.h>

using namespace Workers::process;
using namespace std::chrono_literals;

int main(int argc, char** argv) {
    if (argc != 3) return 90;
    const std::string_view scenario = argv[1];
    ProcessSpec config; config.legacy_request_reply = true;
    config.executable = argv[2];
    config.startup_timeout = 500ms;
    config.request_timeout = 500ms;
    config.shutdown_timeout = 500ms;
    if (scenario == "fd3") {
        // This is a dedicated probe process: closing these does not affect Catch2.
        ::close(3);
        ::close(4);
        // Do not open anything before start(): socketpair should reuse 3 and 4.
        config.arguments = {"echo"};
    } else if (scenario == "inheritance") {
        int fd = ::open("/dev/null", O_RDONLY | O_CLOEXEC);
        if (fd < 0) return 91;
        const int inherited = ::fcntl(fd, F_DUPFD, 50);
        ::close(fd);
        if (inherited != 50) { if (inherited >= 0) ::close(inherited); return 92; }
        // F_DUPFD intentionally creates an inheritable descriptor.
        if (::fcntl(50, F_GETFD) != 0) return 93;
        config.arguments = {"reject-inherited-fd"};
    } else return 94;
    ProcessWorker worker(std::move(config));
    if (!worker.start()) return 1;
    if (worker.state() != State::running) return 2;
    if (!worker.shutdown()) return 3;
    return 0;
}
