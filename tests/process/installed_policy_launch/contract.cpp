#include "../../../tests/support/legacy_request_reply_peer.hpp"
#include <Workers/process/configured_process_worker.hpp>
#ifndef R04_RED
#include <Workers/process/policy_process_worker.hpp>
#endif
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <fcntl.h>
#include <dlfcn.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <unistd.h>
using namespace Workers::process;
using namespace std::chrono_literals;
namespace {
#if defined(__has_feature)
# if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
#  define WORKERS_R04_TEST_SANITIZED 1
# endif
#endif
#if defined(WORKERS_R04_RESOURCE_PROBE_PATH)
constexpr std::uint64_t address_limit = 512ULL * 1024 * 1024; // independent kernel probe
#elif defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__) || defined(WORKERS_R04_TEST_SANITIZED)
constexpr std::uint64_t address_limit = 1ULL << 50; // sanitizer shadow memory
#else
constexpr std::uint64_t address_limit = 512ULL * 1024 * 1024;
#endif
bool within_limit(int resource, std::uint64_t maximum) {
    rlimit current{};
    return ::getrlimit(resource, &current) == 0 && current.rlim_cur <= maximum && current.rlim_max <= maximum;
}
void require(bool ok, const char* text) { if (!ok) throw std::runtime_error(text); }
int child(const std::string& mode) {
    if (mode == "policy") {
        rlimit files{};
        if (::getrlimit(RLIMIT_NOFILE, &files) || files.rlim_cur > 64 || files.rlim_max > 64) return 21;
        if (::prctl(PR_GET_NO_NEW_PRIVS, 0, 0, 0, 0) != 1) return 22;
        if (::fcntl(50, F_GETFD) != -1) return 23;
        const auto* env = std::getenv("WORKERS_R04_TEST");
        if (!env || std::string(env) != "explicit=value") return 24;
    } else if (mode == "resources") {
        if (!within_limit(RLIMIT_CPU, 120) || !within_limit(RLIMIT_AS, address_limit) || !within_limit(RLIMIT_CORE, 0)) return 30;
    } else if (mode == "preload") {
        const auto* observed = std::getenv("WORKERS_R04_PRELOAD_OBSERVED");
        if (!observed || std::string(observed) != "yes") return 31;
    } else if (mode == "inherit") {
        const auto* env = std::getenv("WORKERS_R04_TEST");
        if (!env || std::string(env) != "inherited=value") return 25;
    } else if (mode == "fail") { return 26; }
    LegacyRequestReplyPeer channel;
    auto deadline = [] { return LegacyRequestReplyPeer::Deadline::clock::now() + 5s; };
    if (!channel.start(ChildMode::basic, deadline())) return 27;
    bool first = true;
    for (;;) {
        auto event = channel.receive(deadline());
        if (!event.status) return 28;
        if (event.kind == ChildEventKind::shutdown) return 0;
        if (mode == "slow" && first) std::this_thread::sleep_for(150ms);
        first = false;
        if (event.kind != ChildEventKind::request || !channel.reply(event.id, std::move(event.payload), deadline())) return 29;
    }
}
ProcessSpec spec(const char* self, std::string mode = "policy") {
    ProcessSpec result; result.legacy_request_reply = true;
    result.executable = std::filesystem::absolute(self);
    result.arguments = {"--child", std::move(mode)};
    result.environment = {"WORKERS_R04_TEST=explicit=value"};
    result.max_frame_size = 8;
    return result;
}
std::string target_preload(const char* fixture) {
    // Dynamic sanitizer runtimes must remain first in the loader order. Do not
    // disable link-order or diagnostic checks to exercise the loader fixture.
    for (const char* symbol : {"__asan_init", "__tsan_init"}) {
        if (void* address = ::dlsym(RTLD_DEFAULT, symbol)) {
            Dl_info info{};
            if (::dladdr(address, &info) && info.dli_fname && std::string(info.dli_fname).find(".so") != std::string::npos)
                return std::string("LD_PRELOAD=") + info.dli_fname + ":" + fixture;
        }
    }
    return std::string("LD_PRELOAD=") + fixture;
}
}
int main(int argc, char** argv) {
    if (argc == 3 && std::string(argv[1]) == "--child") return child(argv[2]);
    try {
        require(argc == 3, "expected absolute launcher and test preload paths");
        const int parent_nnp = ::prctl(PR_GET_NO_NEW_PRIVS, 0, 0, 0, 0);
        rlimit before{}; require(::getrlimit(RLIMIT_NOFILE, &before) == 0, "parent limit query");
        const int base = ::open("/dev/null", O_RDONLY | O_CLOEXEC);
        require(base >= 0 && ::dup2(base, 50) == 50, "parent fd fixture");
        ::close(base);
        {
            std::jthread concurrent([](std::stop_token stop) { while (!stop.stop_requested()) std::this_thread::sleep_for(1ms); });
#ifdef R04_RED
            ConfiguredProcessWorker worker(spec(argv[0]), IpcLimits{8,8,1,4096});
#else
            ProcessPolicy policy;
            policy.resources.open_files = 64;
            policy.sandbox.prevent_privilege_gain = true;
            PolicyProcessWorker worker(spec(argv[0]), IpcLimits{8,8,1,4096}, policy, argv[1]);
#endif
            auto started = worker.start();
            require(static_cast<bool>(started), "child did not observe required kernel limits before READY");
            ByteBuffer data{std::byte{1}, std::byte{2}};
            auto reply = worker.request(data);
            require(reply.status && reply.payload == data, "policy-backed echo failed");
            require(worker.request(ByteBuffer(9)).status.code == ErrorCode::resource_limit, "frame bound lost");
            require(worker.request(data).status && worker.shutdown(), "bounded IPC recovery/shutdown failed");
        }
        rlimit after{}; require(::getrlimit(RLIMIT_NOFILE, &after) == 0 && before.rlim_cur == after.rlim_cur && before.rlim_max == after.rlim_max && ::fcntl(50,F_GETFD) >= 0, "parent state changed");
        require(::prctl(PR_GET_NO_NEW_PRIVS, 0, 0, 0, 0) == parent_nnp, "parent privilege state changed");
        ::close(50);
        std::cout << "PASS: real policy before READY, parent unchanged, bounded IPC\n";
#ifndef R04_RED
        {
            ProcessPolicy policy;
            policy.resources.cpu_seconds = 120;
            policy.resources.address_space_bytes = address_limit;
            policy.resources.core_bytes = 0;
            auto resource_spec = spec(argv[0], "resources");
#ifdef WORKERS_R04_RESOURCE_PROBE_PATH
            resource_spec.executable = WORKERS_R04_RESOURCE_PROBE_PATH;
            resource_spec.arguments.clear();
#endif
            PolicyProcessWorker worker(std::move(resource_spec), {}, policy, argv[1]);
            require(worker.start() && worker.shutdown(), "other resource limits not applied before READY");
        }
        std::cout << "PASS: CPU, address space and core kernel upper bounds\n";
        {
            ProcessPolicy policy;
            policy.resources.open_files = 64;
            policy.sandbox.prevent_privilege_gain = true;
            auto s = spec(argv[0], "preload");
            s.environment = {target_preload(argv[2])};
            PolicyProcessWorker worker(std::move(s), {}, policy, argv[1]);
            require(worker.start() && worker.shutdown(), "target loader ran before policy or did not receive target environment");
        }
        std::cout << "PASS: target loader environment activated only after policy\n";
        auto refused = [&](ProcessPolicy policy, ErrorCode expected) {
            PolicyProcessWorker worker(spec(argv[0], "fail"), {}, policy, argv[1]);
            require(worker.start().code == expected && worker.state() == State::failed && !worker.exit(), "policy not rejected before spawn");
        };
        ProcessPolicy p; p.sandbox.network_denied = true; refused(p, ErrorCode::unsupported_feature);
        p = {}; p.sandbox.filesystem_restricted = true; refused(p, ErrorCode::unsupported_feature);
        p = {}; p.sandbox.privileges_dropped = true; refused(p, ErrorCode::unsupported_feature);
        p = {}; p.sandbox.syscalls_restricted = true; refused(p, ErrorCode::unsupported_feature);
        p = {}; p.sandbox.namespaces_isolated = true; refused(p, ErrorCode::unsupported_feature);
        p = {}; p.resources.process_count = 1; refused(p, ErrorCode::unsupported_feature);
        p = {}; p.resources.open_files = 3; refused(p, ErrorCode::invalid_configuration);
        p = {}; p.resources.cpu_seconds = 0; refused(p, ErrorCode::invalid_configuration);
        p = {}; p.resources.address_space_bytes = 0; refused(p, ErrorCode::invalid_configuration);
        p = {}; p.resources.open_files = UINT64_MAX; refused(p, ErrorCode::invalid_configuration);
        std::cout << "PASS: unsupported and invalid policies rejected before spawn\n";
        {
            PolicyProcessWorker worker(spec(argv[0]), IpcLimits{0,8,1,4096}, {}, argv[1]);
            require(worker.start().code == ErrorCode::invalid_configuration && !worker.exit(), "invalid IPC budget accepted");
        }
        {
            auto s = spec(argv[0]); s.environment = {"X=" + std::string(65536,'x')};
            PolicyProcessWorker worker(std::move(s), {}, {}, argv[1]);
            require(worker.start().code == ErrorCode::resource_limit && !worker.exit(), "oversized launch configuration accepted");
        }
        std::cout << "PASS: invalid IPC budget and oversized launch configuration rejected\n";
        {
            PolicyProcessWorker worker(spec(argv[0]), {}, {}, "/nonexistent/workers-policy-launcher");
            require(worker.start().code == ErrorCode::spawn_failed && !worker.exit(), "missing launcher not rejected");
        }
        {
            auto s = spec(argv[0]); s.executable = "/nonexistent/workers-r04-target";
            PolicyProcessWorker worker(std::move(s), {}, {}, argv[1]);
            require(!worker.start() && worker.state() == State::failed && worker.exit().has_value(), "missing target not reaped");
        }
        std::cout << "PASS: missing launcher and target fail closed\n";
        {
            require(::setenv("WORKERS_R04_TEST", "inherited=value", 1) == 0, "setenv failed");
            auto s = spec(argv[0], "inherit"); s.environment.clear();
            PolicyProcessWorker worker(std::move(s), {}, {}, argv[1]);
            require(worker.start() && worker.shutdown(), "inherited target environment lost");
            ::unsetenv("WORKERS_R04_TEST");
        }
        std::cout << "PASS: target environment inheritance preserved\n";
        {
            PolicyProcessWorker worker(spec(argv[0], "fail"), {}, {}, argv[1]);
            require(!worker.start() && worker.state() == State::failed && worker.exit().has_value(), "failed READY not collected");
        }
        std::cout << "PASS: failed READY retains synchronous reap contract\n";
        {
            ProcessPolicy policy;
            policy.resources.open_files = 64;
            PolicyProcessWorker worker(spec(argv[0], "inherit"), {}, policy, argv[1]);
            require(!worker.start() && worker.state() == State::failed, "unready target accepted");
        }
        {
            auto s = spec(argv[0], "inherit");
            s.executable = "/bin/sleep"; s.arguments = {"5"}; s.startup_timeout = 100ms;
            PolicyProcessWorker worker(std::move(s), {}, {}, argv[1]);
            require(worker.start().code == ErrorCode::startup_timeout && worker.state() == State::failed && worker.exit().has_value(), "policy READY timeout not collected");
        }
        std::cout << "PASS: policy READY deadline and cleanup\n";
        {
            PolicyProcessWorker worker(spec(argv[0], "inherit"), {}, {}, "/bin/false");
            require(worker.start().code == ErrorCode::spawn_failed && worker.state() == State::failed && worker.exit().has_value(), "launcher closure not collected");
        }
        std::cout << "PASS: launcher setup failure and cleanup\n";
        {
            auto s = spec(argv[0], "slow"); s.request_timeout = 40ms;
            PolicyProcessWorker worker(std::move(s), IpcLimits{8,8,1,4096}, {}, argv[1]);
            require(static_cast<bool>(worker.start()), "policy timeout fixture start failed");
            ByteBuffer data{std::byte{1}};
            require(worker.request_with_timeout_action(data, static_cast<TimeoutAction>(-1)).status.code == ErrorCode::invalid_configuration, "unknown timeout action accepted");
            require(worker.request_with_timeout_action(data, TimeoutAction::keep_worker).status.code == ErrorCode::request_timeout, "keep-worker timeout failed");
            require(worker.request(data).status.code == ErrorCode::resource_limit, "late reply reservation not retained");
            std::this_thread::sleep_for(200ms);
            require(worker.request(data).status && worker.state() == State::running, "late reply reservation not recovered");
            std::stop_source cancelled; cancelled.request_stop();
            require(worker.request_with_hard_cancel(data, cancelled.get_token()).status.code == ErrorCode::request_cancelled, "pre-admission cancel failed");
            require(worker.request(data).status && worker.shutdown_with_deadlines(0ms, 1s), "cancel recovery or shutdown failed");
        }
        std::cout << "PASS: policy timeout, admission recovery, cancel and shutdown\n";
#endif
    } catch (const std::exception& e) { std::cerr << "FAIL: " << e.what() << '\n'; return 1; }
}
