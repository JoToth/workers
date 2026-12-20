#include <Workers/Workers.hpp>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <thread>
#include <csignal>
using namespace Workers;
using namespace std::chrono_literals;
#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " << #x << '\n'; std::abort(); } } while(false)

// Former facade executable scenarios now exercise the retained explicit
// runtime facility. Keep all process lifecycle assertions in this regression.
namespace {
using Workers::execution::Runtime;
using Workers::execution::WorkerId;
using Workers::execution::ContextSpec;
using Workers::execution::WorkerPlan;
std::unique_ptr<Runtime> test_runtime;
struct RuntimeHandle {
    WorkerId id;
    Workers::Status acquisition;
    explicit operator bool() const { return bool(acquisition); }
    Workers::Status status() const { return acquisition; }
    auto process_exit() const { return test_runtime->process_exit(id); }
    auto start() const { return test_runtime->start(id); }
    auto stop() const { return test_runtime->stop(id); }
    auto remove() const { return test_runtime->remove(id); }
    template<class F> auto push(F&& task) const { return test_runtime->push(execution::PushOptions{.worker=id}, std::forward<F>(task)); }
};
RuntimeHandle make_worker(ContextSpec options = {}) {
    if (!test_runtime) test_runtime = std::make_unique<Runtime>();
    auto w=test_runtime->create_worker(WorkerPlan{test_runtime->root(), std::move(options), {}});
    if (!w) return {{}, w.status()};
    auto status=test_runtime->start(*w);
    if (!status) (void)test_runtime->remove(*w);
    return {*w,status};
}
}
static process::ProcessExit wait_exit(const RuntimeHandle& worker) {
    const auto limit = std::chrono::steady_clock::now() + 3s;
    do {
        const auto result = worker.process_exit();
        CHECK(result);
        if (*result) return **result;
        std::this_thread::sleep_for(2ms);
    } while (std::chrono::steady_clock::now() < limit);
    std::abort();
}
int main() {
    auto child = make_worker({.placement=Placement::child, .executable="/bin/false"});
    CHECK(child);
    CHECK(wait_exit(child).exit_code == 1);
    CHECK(!test_runtime->try_get_worker({.placement=Placement::child}));
    CHECK(child.start().code == ErrorCode::invalid_state);
    CHECK(child.stop());
    CHECK(child.process_exit() && child.process_exit().value()->exit_code == 1);
    CHECK(child.start());
    CHECK(wait_exit(child).exit_code == 1);
    CHECK(child.stop()); CHECK(child.remove());
    CHECK(child.process_exit().status().code == ErrorCode::stale_handle);
    auto running = make_worker({.placement=Placement::child, .executable="/bin/sleep", .arguments={"60"}});
    CHECK(running); CHECK(running.process_exit() && !*running.process_exit());
    CHECK(test_runtime->try_get_worker({.placement=Placement::child}));
    CHECK(running.start());
    auto rejected = running.push([]{std::abort();});
    CHECK(!rejected && rejected.status().code == ErrorCode::unsupported_feature);
    CHECK(!test_runtime->push({.placement=Placement::child}, []{std::abort();}));
    auto local = make_worker(); CHECK(local);
    auto admitted = test_runtime->push([]{return 17;}); CHECK(admitted); auto task=std::move(admitted).value();
    CHECK(task.wait_until(std::chrono::steady_clock::now()+2s)); CHECK(*task.take_result()==17);
    CHECK(local.process_exit().status().code==ErrorCode::unsupported_feature);
    CHECK(running.stop());
    CHECK(running.process_exit().value()->signal==SIGTERM);
    CHECK(running.remove());
    CHECK(make_worker({.placement=Placement::child,.executable="/nonexistent/workers-u04b1"}).status().code==ErrorCode::startup_failed);
    CHECK(make_worker({.placement=Placement::child,.lanes=2,.executable="/bin/true"}).status().code==ErrorCode::unsupported_feature);
    CHECK(make_worker({.placement=Placement::child,.executable="/bin/true",.isolation=IsolationRequirement::required}).status().code==ErrorCode::unsupported_feature);
    CHECK(make_worker({.placement=Placement::child,.executable="/bin/true",.timeout={.process={.request=1s}}}).status().code==ErrorCode::unsupported_feature);
    CHECK(make_worker({.placement=Placement::child,.executable="/bin/true",.timeout={.process={.reap=-1ms}}}).status().code==ErrorCode::invalid_configuration);
    CHECK(make_worker({.arguments={"unused"}}).status().code==ErrorCode::invalid_configuration);
    auto configured = make_worker({.placement=Placement::child,.executable="/bin/sleep",.timeout={.process={.shutdown=1s,.reap=1s}},.arguments={"60"}});
    CHECK(configured); CHECK(configured.stop()); CHECK(configured.process_exit().value()->signal==SIGTERM);
    // SIGTERM ignored by the spawned program: bounded shutdown must escalate,
    // retain the cleanup obligation on timeout, and permit explicit retry.
    const auto previous = std::signal(SIGTERM, SIG_IGN);
    CHECK(previous != SIG_ERR);
    auto stubborn = make_worker({.placement=Placement::child,.executable="/bin/sleep",.timeout={.process={.shutdown=20ms,.reap=1s}},.arguments={"60"}});
    CHECK(std::signal(SIGTERM, previous) != SIG_ERR);
    CHECK(stubborn);
    CHECK(stubborn.stop().code == ErrorCode::cleanup_pending);
    CHECK(stubborn.process_exit() && stubborn.process_exit().value()->signal==SIGKILL);
    CHECK(stubborn.stop()); CHECK(stubborn.remove());
    CHECK(make_worker({.placement=Placement::child,.executable=std::string("/bin/true\0x",11)}).status().code==ErrorCode::invalid_configuration);
    CHECK(test_runtime->close()); CHECK(configured.process_exit() && *configured.process_exit());
    test_runtime=std::make_unique<execution::Runtime>();
    CHECK(configured.process_exit().status().code==ErrorCode::stale_handle);
    CHECK(make_worker({.placement=Placement::child,.executable="/bin/sleep",.arguments={"60"}}));
    CHECK(test_runtime->try_get_worker({.placement=Placement::child})); CHECK(test_runtime->close());
}
