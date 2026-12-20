#include <Workers/Workers.hpp>
#include <Workers/queue/message.hpp>

#include <array>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <fcntl.h>
#include <iostream>
#include <mqueue.h>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <unistd.h>

namespace {
using Workers::Queue::Message;
constexpr int consumers = 4;
constexpr int jobs_per_consumer = 2;
constexpr int jobs = consumers * jobs_per_consumer;
constexpr long frame_size = 128;
constexpr auto io_timeout = std::chrono::seconds(5);

[[noreturn]] void io_error(const char* operation) {
    throw std::system_error(errno, std::generic_category(), operation);
}

timespec deadline() {
    timespec ts{};
    if (::clock_gettime(CLOCK_REALTIME, &ts) == -1) io_error("clock_gettime");
    ts.tv_sec += io_timeout.count();
    return ts;
}

// Example-local transport adapter, not a Workers component. Only the owner
// unlinks a named queue. Children reopen by name after the worker starts.
class NamedQueue {
public:
    NamedQueue(std::string name, int access, bool owner = false)
        : name_(std::move(name)), owner_(owner) {
        mq_attr attributes{};
        attributes.mq_maxmsg = jobs;
        attributes.mq_msgsize = frame_size;
        descriptor_ = owner_ ? ::mq_open(name_.c_str(), access | O_CREAT | O_EXCL,
                                         0600, &attributes)
                             : ::mq_open(name_.c_str(), access);
        if (descriptor_ == static_cast<mqd_t>(-1)) io_error("mq_open");
    }
    ~NamedQueue() {
        ::mq_close(descriptor_);
        if (owner_) ::mq_unlink(name_.c_str());
    }
    NamedQueue(const NamedQueue&) = delete;
    NamedQueue& operator=(const NamedQueue&) = delete;

    void send(const Message& message) const {
        // Demo framing: topic + newline + opaque bytes; no app registry.
        if (message.topic.empty() || message.topic.find('\n') != std::string::npos)
            throw std::runtime_error("invalid demo topic");
        std::string frame = message.topic + '\n';
        frame.append(message.body.begin(), message.body.end());
        if (frame.size() > frame_size) throw std::runtime_error("demo frame too large");
        const auto until = deadline();
        while (::mq_timedsend(descriptor_, frame.data(), frame.size(), 0, &until) == -1) {
            if (errno != EINTR) io_error("mq_timedsend");
        }
    }

    Message receive() const {
        std::array<char, frame_size> frame{};
        const auto until = deadline();
        ssize_t size;
        do {
            size = ::mq_timedreceive(descriptor_, frame.data(), frame.size(), nullptr, &until);
        } while (size == -1 && errno == EINTR);
        if (size == -1) io_error("mq_timedreceive");
        const std::string data(frame.data(), static_cast<std::size_t>(size));
        const auto split = data.find('\n');
        if (split == std::string::npos || split == 0)
            throw std::runtime_error("invalid demo frame");
        return {data.substr(0, split), {data.begin() + split + 1, data.end()}};
    }
private:
    std::string name_;
    bool owner_;
    mqd_t descriptor_;
};

Message message(std::string topic, const std::string& text) {
    return {std::move(topic), {text.begin(), text.end()}};
}

std::istringstream payload(const Message& value, const char* expected_topic) {
    if (value.topic != expected_topic) throw std::runtime_error("unexpected topic");
    return std::istringstream(std::string(value.body.begin(), value.body.end()));
}

// Application body: no Workers IPC, operation registry or injected index.
void consumer_body(const std::string& input, const std::string& output, int quota) {
    NamedQueue pending(input, O_RDONLY);
    NamedQueue completed(output, O_WRONLY);
    // Fixed quota keeps this finite example deterministic: each process must
    // receive two distinct jobs; none is addressed to any particular process.
    for (int i = 0; i < quota; ++i) {
        auto data = payload(pending.receive(), "job");
        int id{};
        if (!(data >> id) || id < 1 || id > jobs || (data >> std::ws && !data.eof()))
            throw std::runtime_error("invalid job");
        completed.send(message("result", std::to_string(id) + ' ' +
            std::to_string(::getpid()) + ' ' + std::to_string(id * id)));
    }
}

bool wait_for_bodies(const Workers::WorkerHandle& group) {
    const auto until = std::chrono::steady_clock::now() + io_timeout;
    while (std::chrono::steady_clock::now() < until) {
        const auto result = group.body_result();
        if (!result) return false;
        if (*result) return bool(**result);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
}

int run(int argc, char** argv) {
    if (argc != 1 && argc != 4) throw std::runtime_error("usage: process_group_message_queue [cgroup-path memory-bytes cpu-quota-us]");
    const auto suffix = std::to_string(::getpid()) + '-' + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count());
    const std::string input = "/workers-jobs-" + suffix;
    const std::string output = "/workers-results-" + suffix;
    NamedQueue pending(input, O_WRONLY, true);
    NamedQueue completed(output, O_RDONLY, true);

    // Start from a quiescent, single-threaded parent; no host worker before this.
    Workers::WorkerOptions options{.placement = Workers::Placement::process_group, .processes = consumers};
    if (argc == 4) {
        options.isolation = Workers::IsolationRequirement::required;
        options.cgroup = Workers::open_cgroup({.path = argv[1],
            .maximum_memory_bytes = std::stoull(argv[2]), .cpu_quota_us = std::stoull(argv[3])});
    }
    auto group = Workers::create_worker(
        options,
        consumer_body, input, output, jobs_per_consumer);
    bool success = false;
    if (group) {
        try {
            for (int id = 1; id <= jobs; ++id)
                pending.send(message("job", std::to_string(id)));
            std::set<int> received;
            std::set<long> pids;
            for (int i = 0; i < jobs; ++i) {
                auto data = payload(completed.receive(), "result");
                int id{}, square{};
                long pid{};
                if (!(data >> id >> pid >> square) || (data >> std::ws && !data.eof()) ||
                    id < 1 || id > jobs || pid <= 0 || pid == ::getpid() ||
                    square != id * id || !received.insert(id).second)
                    throw std::runtime_error("invalid or duplicate result");
                pids.insert(pid);
                std::cout << "job " << id << " -> " << square << " (pid " << pid << ")\n";
            }
            success = received.size() == jobs && pids.size() == consumers && wait_for_bodies(group);
            if (success) std::cout << "Processed " << jobs << " jobs across " << pids.size()
                                   << " distinct child processes.\n";
        } catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
        }
        const auto stopped = group.stop();
        const auto removed = stopped ? group.remove() : stopped;
        success = success && stopped && removed;
    } else {
        std::cerr << "Could not start process group\n";
    }
    const auto shutdown = Workers::stop();
    return success && shutdown ? 0 : 1;
}
} // namespace

int main(int argc, char** argv) {
    try {
        return run(argc, argv);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
