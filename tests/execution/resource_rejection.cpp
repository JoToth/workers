// Negative resource and supervision contracts; no delegated cgroup required.
// A regular temporary file tests only the cpuset text reader, never kernel
// cgroup creation or enforcement. All thread lifecycle checks use real threads.
#include <Workers/Workers.hpp>
#include "../../src/runtime/cpuset.hpp"
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <unistd.h>

using namespace Workers;
using namespace Workers::runtime::detail;
using namespace std::chrono_literals;
#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " << #x << '\n'; std::abort(); } } while(false)

static std::optional<CpuList> read_text(const std::string& text) {
    auto close_file = [](std::FILE* file) { std::fclose(file); };
    std::unique_ptr<std::FILE, decltype(close_file)> file(std::tmpfile(), close_file);
    CHECK(file);
    CHECK(std::fwrite(text.data(), 1, text.size(), file.get()) == text.size());
    CHECK(std::fflush(file.get()) == 0);
    CHECK(std::fseek(file.get(), 0, SEEK_SET) == 0);
    return read_cpu_list(::fileno(file.get()));
}
static void reader_contract() {
    CHECK(!read_cpu_list(-1));
    int pipefd[2]; CHECK(::pipe(pipefd) == 0);
    CHECK(!read_cpu_list(pipefd[1])); // EBADF: write-only end, not a blocking read
    CHECK(::close(pipefd[0]) == 0); CHECK(::close(pipefd[1]) == 0);
    CHECK(!read_text(""));
    CHECK(!read_text("0-2")); // truncated/missing newline
    CHECK(read_text("\n") == std::optional<CpuList>(CpuList{}));
    CHECK(read_text("4,0-2\n") == std::optional<CpuList>({0,1,2,4}));
    CHECK(!read_text("0-2,2\n"));
    CHECK(!read_text(std::string(16384, '1') + '\n'));
    // Valid data crossing the internal 1024-byte read boundary.
    CpuList cpus;
    for (std::size_t cpu=0; cpu<CPU_SETSIZE; ++cpu) cpus.push_back(cpu);
    CHECK(read_text(format_cpu_list(cpus) + '\n') == std::optional<CpuList>(cpus));
}
static void check_failed_group(const CgroupHandle& group, ErrorCode expected) {
    CHECK(group.specified() && !group);
    CHECK(group.status().code == expected);
    CHECK(group.remove().code == expected);
    CHECK(group.requested_affinity().status().code == expected);
    CHECK(group.effective_affinity().status().code == expected);
    CHECK(group.affinity_report().status().code == expected);
}
static void await(const std::atomic<bool>& flag) {
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    while (!flag.load() && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(1ms);
    CHECK(flag.load());
}
int main() {
    reader_contract();
    CgroupHandle empty;
    CHECK(empty.requested_affinity().status().code == ErrorCode::stale_handle);
    CHECK(empty.effective_affinity().status().code == ErrorCode::stale_handle);
    CHECK(empty.affinity_report().status().code == ErrorCode::stale_handle);
    const auto failed = create_cgroup({.delegated_path="relative", .name="invalid", .cpus={0}});
#if WORKERS_ENABLE_PROCESS_RUNTIME
    constexpr auto expected = ErrorCode::invalid_configuration;
#else
    constexpr auto expected = ErrorCode::unsupported_feature;
#endif
    check_failed_group(failed, expected);
    CHECK(create_thread({.cgroup=failed}, []{std::abort();}).status().code == expected);
    CHECK(create_pool({.cgroup=failed}).status().code == expected);
    auto invalid_pool = create_pool({.lanes=1, .affinity={0,1}});
    CHECK(invalid_pool.status().code == ErrorCode::invalid_configuration);
    CHECK(invalid_pool.owned_threads().status().code == ErrorCode::invalid_configuration);
    CHECK(invalid_pool.handled_threads().status().code == ErrorCode::invalid_configuration);
    CHECK(invalid_pool.create_thread({}, []{std::abort();}).status().code == ErrorCode::invalid_configuration);
    CHECK(create_pool({.placement=Placement::child}).status().code == ErrorCode::unsupported_feature);
    auto pool = create_pool({.lanes=2}); CHECK(pool);
    auto other = create_pool(); CHECK(other);
    CHECK(pool.create_thread({.cgroup=failed}, []{std::abort();}).status().code == expected);
    CHECK(!pool.create_thread({.affinity={CPU_SETSIZE}}, []{std::abort();}));
    CHECK(pool.owned_threads().value() == 2 && pool.handled_threads().value() == 0);
    std::atomic<bool> entered{}, stopped{};
    auto external = create_thread({}, [&](std::stop_token token) {
        entered = true;
        while (!token.stop_requested()) std::this_thread::sleep_for(1ms);
        stopped = true;
    }); CHECK(external); await(entered);
    CHECK(external.body_result() && !*external.body_result());
    CHECK(pool.add(external, {.stop_with_pool=true}));
    CHECK(other.remove(external).code == ErrorCode::invalid_state);
    CHECK(pool.add(external, {.stop_with_pool=false})); // update, not duplicate
    CHECK(pool.handled_threads().value() == 1);
    CHECK(pool.stop()); CHECK(!stopped.load());
    CHECK(pool.create_thread({}, []{std::abort();}).status().code == ErrorCode::invalid_state);
    CHECK(pool.add(external).code == ErrorCode::invalid_state);
    CHECK(pool.remove(external));
    CHECK(pool.handled_threads().value() == 0);
    CHECK(pool.start());
    CHECK(external.stop()); await(stopped);
    CHECK(pool.add(external).code == ErrorCode::invalid_state);
    CHECK(external.remove());
    CHECK(pool.add(external).code == ErrorCode::stale_handle);
    CHECK(pool.remove(external).code == ErrorCode::stale_handle);
    CHECK(pool.remove());
    CHECK(pool.thread_counts().status().code == ErrorCode::stale_handle);
    CHECK(pool.create_thread({}, []{std::abort();}).status().code == ErrorCode::stale_handle);
    CHECK(other.remove()); CHECK(stop());
    std::cout << "Cpuset reader, failed cgroup propagation and supervision rejection contracts passed.\n";
}
