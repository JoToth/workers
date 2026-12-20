// Public ProcessWorker lifecycle and IPC example (Linux, C++20).
#include <Workers/process/process_worker.hpp>

#include <cstddef>
#include <iostream>
#include <span>
#include <string_view>

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "Usage: workers_example_process_parent <echo-child-executable>\n";
        return 2;
    }

    using namespace Workers::process;
    ProcessSpec spec; spec.legacy_request_reply = true;
    spec.executable = argv[1];
    spec.startup_timeout = std::chrono::seconds(2);
    spec.request_timeout = std::chrono::seconds(2);
    spec.shutdown_timeout = std::chrono::seconds(2);
    spec.max_frame_size = 4096;

    ProcessWorker worker(std::move(spec));
    const auto started = worker.start();
    if (!started) {
        std::cerr << "start failed: " << started.diagnostic << '\n';
        return 1;
    }

    constexpr std::string_view input = "Hello from ProcessWorker";
    const auto* bytes = reinterpret_cast<const std::byte*>(input.data());
    const auto response = worker.request(std::span<const std::byte>(bytes, input.size()));
    if (!response.status) {
        std::cerr << "request failed: " << response.status.diagnostic << '\n';
        (void)worker.shutdown();
        return 1;
    }
    const std::string_view output(reinterpret_cast<const char*>(response.payload.data()),
                                  response.payload.size());
    if (response.id == 0 || output != input) {
        std::cerr << "invalid correlation or echo payload\n";
        (void)worker.shutdown();
        return 1;
    }
    std::cout << "request #" << response.id << ": " << output << '\n';

    const auto stopped = worker.shutdown();
    if (!stopped) {
        std::cerr << "shutdown failed: " << stopped.diagnostic << '\n';
        return 1;
    }
    std::cout << "child stopped\n";
    return 0;
}
