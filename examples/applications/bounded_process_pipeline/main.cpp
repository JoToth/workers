#include <Workers/process/cooperative_process_worker.hpp>
#include <Workers/process/policy_process_worker.hpp>

#include <array>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <future>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <sys/prctl.h>
#include <sys/resource.h>

using namespace Workers::process;
using namespace std::chrono;
namespace fs = std::filesystem;

namespace {
void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}
void require(const Status& status, const char* message) {
    if (!status) throw std::runtime_error(std::string(message) + ": " + status.diagnostic);
}
struct Scratch {
    fs::path path;
    Scratch() {
        auto name = (fs::temp_directory_path() / "workers-pipeline-XXXXXX").string();
        if (!::mkdtemp(name.data())) throw std::runtime_error("mkdtemp failed");
        path = name;
    }
    ~Scratch() { std::error_code ec; fs::remove_all(path, ec); }
    Scratch(const Scratch&) = delete;
    Scratch& operator=(const Scratch&) = delete;
};
ProcessSpec spec_for(const fs::path& child) {
    ProcessSpec spec; spec.legacy_request_reply = true;
    spec.executable = fs::canonical(child);
    spec.max_frame_size = 4096;
    spec.startup_timeout = seconds(4);
    spec.request_timeout = seconds(8);
    spec.shutdown_timeout = seconds(3);
    return spec;
}
IpcLimits one_slot() {
    IpcLimits limits;
    limits.max_queued_outbound_bytes = 4096;
    limits.max_queued_inbound_bytes = 4096;
    limits.max_in_flight_requests = 1;
    return limits;
}
void verify_square(const Response& result) {
    require(result.status, "square request");
    require(result.id != 0 && result.payload == ByteBuffer{std::byte{49}, std::byte{0}}, "invalid square response");
}
void cooperative(const fs::path& child) {
    Scratch scratch;
    const auto marker = scratch.path / "accepted";
    auto spec = spec_for(child);
    spec.arguments = {"cooperative", marker.string()};
    CooperativeProcessWorker worker(std::move(spec), one_slot());
    require(worker.start(), "start cooperative worker");
    std::stop_source stop;
    const std::array hold{std::byte{0}};
    const std::array square{std::byte{7}};
    // The marker makes admission observable without relying on fixed sleeps.
    auto pending = std::async(std::launch::async, [&] { return worker.request(hold, stop.get_token()); });
    const auto admission_deadline = steady_clock::now() + seconds(3);
    while (!fs::exists(marker) && steady_clock::now() < admission_deadline)
        std::this_thread::sleep_for(milliseconds(2));
    const bool accepted = fs::exists(marker);
    Response saturated;
    if (accepted) saturated = worker.request(square);
    stop.request_stop();
    const auto cancelled = pending.get();
    require(accepted, "child did not accept the long job");
    require(saturated.status.code == ErrorCode::resource_limit, "expected bounded admission rejection");
    require(cancelled.status.code == ErrorCode::request_cancelled, "expected cooperative cancellation");
    // Cancellation does not instantly free an admitted reservation. Wait for
    // the terminal peer reply; retry only requests refused before admission.
    const auto recovery_deadline = steady_clock::now() + seconds(3);
    Response result;
    do {
        result = worker.request(square);
        if (result.status.code != ErrorCode::resource_limit) break;
        std::this_thread::sleep_for(milliseconds(2));
    } while (steady_clock::now() < recovery_deadline);
    verify_square(result);
    require(worker.state() == State::running, "worker did not survive cancellation");
    require(worker.shutdown(), "shutdown cooperative worker");
    std::cout << "accepted=1 backpressure=resource_limit cancelled=1 recovered_square=49\n";
}
void policy(const fs::path& child, const fs::path& launcher) {
    auto spec = spec_for(child);
    spec.arguments = {"policy"};
    ProcessPolicy policy;
    policy.resources.open_files = 64;
    policy.sandbox.prevent_privilege_gain = true;
    rlimit before{}, after{};
    require(::getrlimit(RLIMIT_NOFILE, &before) == 0, "read parent limit");
    const int nnp = ::prctl(PR_GET_NO_NEW_PRIVS, 0, 0, 0, 0);
    require(nnp >= 0, "read parent no_new_privs");
    PolicyProcessWorker worker(std::move(spec), one_slot(), policy, fs::canonical(launcher));
    require(worker.start(), "start policy worker");
    const std::array square{std::byte{7}};
    verify_square(worker.request(square));
    require(worker.shutdown(), "shutdown policy worker");
    require(::getrlimit(RLIMIT_NOFILE, &after) == 0 && before.rlim_cur == after.rlim_cur &&
            before.rlim_max == after.rlim_max && ::prctl(PR_GET_NO_NEW_PRIVS, 0, 0, 0, 0) == nnp,
            "parent policy changed");
    std::cout << "child_nofile_le=64 child_no_new_privs=1 parent_unchanged=1 square=49\n";
}
}
int main(int argc, char** argv) {
    try {
        if (argc == 3 && std::string_view(argv[1]) == "cooperative") cooperative(argv[2]);
        else if (argc == 4 && std::string_view(argv[1]) == "policy") policy(argv[2], argv[3]);
        else { std::cerr << "Usage: bounded_process_pipeline cooperative CHILD | policy CHILD LAUNCHER\n"; return 2; }
        return 0;
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
