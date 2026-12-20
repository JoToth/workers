// Separate process: closing stdio in a Catch2 host would corrupt the test runner.
// Normal main return allows gcov to flush instrumented process library counters.
#include <Workers/process/process_worker.hpp>
#include <chrono>
#include <unistd.h>

int main(int argc, char** argv) {
    if (argc != 2) return 10;
    // Force socketpair() to allocate descriptors 0 and 1. Both addclose
    // file-action branches must execute, and child fd 3 must survive exec.
    ::close(STDIN_FILENO);
    ::close(STDOUT_FILENO);
    Workers::process::ProcessSpec cfg; cfg.legacy_request_reply = true;
    cfg.executable = argv[1];
    cfg.arguments = {"echo"};
    cfg.startup_timeout = std::chrono::milliseconds(1500);
    cfg.request_timeout = std::chrono::milliseconds(1000);
    cfg.shutdown_timeout = std::chrono::milliseconds(1000);
    Workers::process::ProcessWorker worker(cfg);
    if (!worker.start()) return 11;
    const Workers::process::ByteBuffer data{std::byte{0x42}};
    auto response = worker.request(data);
    if (!response.status || response.payload != data) return 12;
    return worker.shutdown() ? 0 : 13;
}
