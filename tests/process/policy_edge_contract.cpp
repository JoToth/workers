// R04 qualification: deterministic local failure cases, no production hooks.
#include <Workers/process/policy_process_worker.hpp>
#include <iostream>
#include <new>
#include <stdexcept>
#include <chrono>
#include "protocol.hpp"
using namespace Workers::process;
using namespace Workers::process::detail;
using namespace std::chrono_literals;
namespace { bool fail_next = false; }
extern "C" void* __real__Znwm(std::size_t);
extern "C" void* __wrap__Znwm(std::size_t n) {
    if (fail_next) { fail_next = false; throw std::bad_alloc{}; }
    return __real__Znwm(n);
}
namespace {
void require(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
ProcessSpec spec() { ProcessSpec s; s.legacy_request_reply = true; s.executable = "/bin/true"; s.environment = {"X=y"}; return s; }
void reject(ProcessSpec s, const std::filesystem::path& launcher, ErrorCode expected) {
    PolicyProcessWorker w(std::move(s), {}, {}, launcher);
    require(w.start().code == expected && w.state() == State::failed && !w.exit(), "pre-spawn rejection contract");
}
}
int main(int argc, char** argv) {
    // Test-only launcher: deterministic explicit setup refusal, no target exec.
    if (argc == 1) {
        auto deadline = std::chrono::steady_clock::now() + 2s;
        Frame configuration{};
        if (!read_frame(3, configuration, 65536, deadline)) return 8;
        return write_frame(3, {Type::response, 0, {std::byte{1}}}, deadline) ? 1 : 9;
    }
    try {
        require(argc == 2, "expected real launcher path");
        const std::filesystem::path launcher(argv[1]);
        reject(spec(), "relative-launcher", ErrorCode::invalid_configuration);
        auto s = spec(); s.arguments.resize(1024, "x"); reject(std::move(s), launcher, ErrorCode::resource_limit);
        s = spec(); s.arguments.resize(1023, "x"); reject(std::move(s), launcher, ErrorCode::resource_limit);
        {
            PolicyProcessWorker w(spec(), {}, {}, launcher);
            fail_next = true;
            const auto result = w.start();
            require(!fail_next && result.code == ErrorCode::resource_limit && w.state() == State::failed && !w.exit(), "allocation failure not contained before spawn");
        }
        {
            PolicyProcessWorker w(spec(), {}, {}, std::filesystem::absolute(argv[0]));
            const auto result = w.start();
            require(result.code == ErrorCode::spawn_failed && w.state() == State::failed && w.exit().has_value(), "launcher refusal not synchronously collected");
        }
        std::cout << "PASS: policy path, entry budgets, allocation failure and setup refusal\n";
    } catch (const std::exception& e) { std::cerr << "FAIL: " << e.what() << '\n'; return 1; }
}
