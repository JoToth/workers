// Process Worker Farm: installed public API only (Linux, C++20).
#include <Workers/process/process_worker.hpp>
#include <Workers/runtime/process_message_admission.hpp>
#include <Workers/runtime/process_pool_supervisor.hpp>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <limits>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <sys/wait.h>
#include <unistd.h>

#include <cstddef>
#include <iostream>
#include <span>
#include <string_view>

namespace {
int baseline(const char* executable) {
    using namespace Workers::process;
    ProcessSpec spec; spec.legacy_request_reply = true;
    spec.executable = executable;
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

using namespace Workers::process;
using namespace Workers::runtime;
using namespace std::chrono_literals;
constexpr std::size_t slot_count = 3;
constexpr unsigned job_count = 12;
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
    DomainTree tree;
    DomainHandle target = tree.create_child(tree.root(), CapabilitySet::of({Capability::message_receive})).value();
    std::array<MessageIdentity, slot_count> identities{make_sender(), make_sender(), make_sender()};
    std::unique_ptr<ProcessPool> pool;
    std::array<std::unique_ptr<Binding>, slot_count> bindings;
    std::array<Handle, slot_count> handles{};
    std::array<pid_t, slot_count> pids{};
    MessageIdentity make_sender() {
        auto domain = tree.create_child(tree.root(), CapabilitySet::of({Capability::message_send})).value();
        return {domain, tree.attach_worker(domain).value()};
    }
    Farm(const char* executable, bool budget)
        : pool(budget ? std::make_unique<ProcessPool>(specs(executable), RestartBudget{1, 5min})
                      : std::make_unique<ProcessPool>(specs(executable))) {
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
void workload(const char* executable) {
    Farm farm(executable, false);
    std::set<unsigned> completed;
    std::set<std::size_t> used;
    unsigned checksum = 0, correlated = 0;
    for (unsigned job = 1; job <= job_count; ++job) {
        const auto slot = (job - 1) % slot_count;
        const auto reply = farm.request(*farm.bindings[slot], slot, job);
        require(reply.pid == farm.pids[slot] && farm.pool->is_current(farm.handles[slot]), "unexpected slot lifetime");
        require(completed.insert(reply.job).second, "duplicate job");
        used.insert(slot);
        checksum += reply.square;
        ++correlated;
    }
    require(completed.size() == job_count && used.size() == slot_count && checksum == 650, "workload totals mismatch");
    farm.stop();
    std::cout << "jobs=" << job_count << " completed=" << completed.size() << " checksum=" << checksum
              << " slots_used=" << used.size() << " correlated=" << correlated << '\n';
}
void recovery(const char* executable) {
    Farm farm(executable, false);
    Supervisor supervisor;
    const auto monitor_worker = supervisor.attach_worker(supervisor.root()).value();
    require(supervisor.start_worker(monitor_worker), "logical monitor start failed");
    ProcessPoolSupervisor monitor(supervisor, monitor_worker, *farm.pool);
    // Observe the exit first, before periodic ticks can erase its record.
    const unsigned crashes = farm.crash(*farm.bindings[0], farm.handles[0]);
    require_status(monitor.start(), "periodic supervisor start");
    const auto deadline = std::chrono::steady_clock::now() + observation_limit;
    while (farm.pool->is_current(farm.handles[0]) && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(5ms);
    const auto fresh = farm.replacement(farm.handles[0]);
    const unsigned replacements = fresh.generation != farm.handles[0].generation;
    unsigned callbacks = 0;
    const bool stale_rejected = farm.denied(*farm.bindings[0], 3, callbacks) && callbacks == 0;
    const bool healthy = farm.healthy_preserved();
    auto rebound = farm.bind(0);
    const bool recovered = farm.verify_new_pid(farm.request(*rebound, 0, 3).pid);
    require(stale_rejected && healthy && recovered, "recovery verification failed");
    require_status(monitor.stop(), "periodic supervisor stop");
    require(supervisor.stop_worker(monitor_worker), "logical monitor stop failed");
    farm.stop();
    std::cout << "crashes=" << crashes << " replacements=" << replacements << " stale_rejected=" << stale_rejected
              << " healthy_preserved=" << healthy << " recovered_ipc=" << recovered << '\n';
}
void restart_budget(const char* executable) {
    Farm farm(executable, true);
    unsigned crashes = farm.crash(*farm.bindings[0], farm.handles[0]);
    require_status(farm.pool->supervise_once(), "first restart");
    const auto fresh = farm.replacement(farm.handles[0]);
    const unsigned replacements = fresh.generation != farm.handles[0].generation;
    auto rebound = farm.bind(0);
    require(farm.verify_new_pid(farm.request(*rebound, 0, 3).pid), "replacement PID unchanged");
    crashes += farm.crash(*rebound, fresh);
    const auto status = farm.pool->supervise_once();
    const bool budget_rejected = status.code == ErrorCode::resource_limit && farm.pool->is_current(fresh) &&
                                 farm.pool->unexpected_exit(fresh).has_value();
    unsigned callbacks = 0;
    require(farm.denied(*rebound, 3, callbacks) && callbacks == 0, "dead slot delivered");
    const bool healthy = farm.healthy_preserved();
    require(budget_rejected && healthy, "restart budget verification failed");
    farm.stop();
    std::cout << "crashes=" << crashes << " replacements=" << replacements << " budget_rejected=" << budget_rejected
              << " healthy_preserved=" << healthy << '\n';
}
void shutdown_rejection(const char* executable) {
    Farm farm(executable, false);
    farm.stop();
    unsigned stopped = 0, invalidated = 0, rejected = 0, callbacks = 0;
    for (std::size_t i = 0; i < slot_count; ++i) {
        errno = 0;
        const auto waited = ::waitpid(farm.pids[i], nullptr, WNOHANG);
        if (waited == -1 && errno == ECHILD) ++stopped;
        if (!farm.pool->is_current(farm.handles[i]) && !farm.pool->slot_handle(i)) ++invalidated;
        if (farm.denied(*farm.bindings[i], 3, callbacks)) ++rejected;
    }
    require(stopped == slot_count && invalidated == slot_count && rejected == slot_count && callbacks == 0,
            "shutdown verification failed");
    std::cout << "slots_stopped=" << stopped << " handles_invalidated=" << invalidated
              << " requests_rejected=" << rejected << " callbacks=" << callbacks << '\n';
}
int usage() {
    std::cerr << "Usage: process_worker_farm <child-executable> [--workload 12 | --recover | --budget | --shutdown]\n";
    return 2;
}
} // namespace
int main(int argc, char** argv) {
    try {
        if (argc >= 2 && (std::string_view(argv[1]).empty() || std::string_view(argv[1]).starts_with("--"))) return usage();
        if (argc == 2) return baseline(argv[1]);
        if (argc == 4 && std::string_view(argv[2]) == "--workload" && std::string_view(argv[3]) == "12")
            workload(argv[1]);
        else if (argc == 3 && std::string_view(argv[2]) == "--recover") recovery(argv[1]);
        else if (argc == 3 && std::string_view(argv[2]) == "--budget") restart_budget(argv[1]);
        else if (argc == 3 && std::string_view(argv[2]) == "--shutdown") shutdown_rejection(argv[1]);
        else return usage();
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "farm verification failed: " << e.what() << '\n';
        return 1;
    }
}
