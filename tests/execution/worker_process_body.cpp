#include <Workers/Workers.hpp>
#include "../../src/process/body_launch.hpp"
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <thread>
#include <unistd.h>
#include <signal.h>
#include <fcntl.h>
#include <cerrno>
#include <string_view>
#ifdef WORKERS_TEST_BODY_COVERAGE
extern "C" void __gcov_dump();
#endif
using namespace Workers;
using namespace std::chrono_literals;
#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " << #x << '\n'; std::abort(); } } while(false)
// pthread_join can return before the exiting task disappears from procfs.
// Wait for the documented observable precondition, not for a launch retry.
static void await_single_threaded() {
    const auto until=std::chrono::steady_clock::now()+2s;
    while (!Workers::process::detail::single_threaded_body_parent() && std::chrono::steady_clock::now()<until)
        std::this_thread::sleep_for(1ms);
    CHECK(Workers::process::detail::single_threaded_body_parent());
}
static void await(const WorkerHandle& worker) {
    auto end=std::chrono::steady_clock::now()+3s;
    while (std::chrono::steady_clock::now()<end) {
        auto result=worker.body_result(); CHECK(result);
        if (*result) return;
        std::this_thread::sleep_for(1ms);
    }
    CHECK(false);
}
int main(int argc, char** argv) {
    CHECK(argc==1 || (argc==2 && std::string_view(argv[1])=="guard"));
    if (argc==2) {
        // Negative contract runs even with a sanitizer-owned helper thread.
        // An explicit live application thread makes rejection deterministic.
        std::jthread live([](std::stop_token t) { while (!t.stop_requested()) std::this_thread::sleep_for(1ms); });
        CHECK(!Workers::process::detail::single_threaded_body_parent());
        CHECK(create_worker({.placement=Placement::child}, [] {std::abort();}).status().code==ErrorCode::unsupported_feature);
        CHECK(create_worker({.placement=Placement::process_group,.processes=2}, [] {std::abort();}).status().code==ErrorCode::unsupported_feature);
        CHECK(!try_get_worker());
        CHECK(stop());
        return 0;
    }
    WorkerOptions child{.placement=Placement::child};
    CHECK(!create_worker(child));
    CHECK(!create_worker(child, [](std::stop_token) {std::abort();}));
    CHECK(!try_get_worker());
    {
        std::jthread live([](std::stop_token t) { while (!t.stop_requested()) std::this_thread::sleep_for(1ms); });
        CHECK(create_worker(child, [] {std::abort();}).status().code==ErrorCode::unsupported_feature);
    }
    CHECK(!try_get_worker());
    await_single_threaded();
    auto isolated=child; isolated.isolation=IsolationRequirement::required;
    CHECK(create_worker(isolated, [] {std::abort();}).status().code==ErrorCode::unsupported_feature);
#ifdef WORKERS_TEST_BODY_COVERAGE
    // A single-threaded body child, before starting any child-local service.
    // Dump only in this test, never in the production fork/exec path.
    auto coverage_child=create_worker(child, [] { __gcov_dump(); });
    CHECK(coverage_child); await(coverage_child);
    CHECK(**coverage_child.body_result());
    CHECK(coverage_child.stop()); CHECK(coverage_child.remove());
    await_single_threaded();
#endif
    auto parent=::getpid(); int value=17;
    const int fd=::open("/dev/null", O_RDONLY); CHECK(fd>=3);
    auto worker=create_worker(child, [](pid_t parent, int& x, int n, int inherited_fd) {
        CHECK(::getpid()!=parent); CHECK(x==17); CHECK(n==25); x=90;
        CHECK(::fcntl(inherited_fd, F_GETFD)==-1 && errno==EBADF);
        auto task=Workers::push([n] { return n+1; });
        CHECK(task); CHECK(task.wait_until(std::chrono::steady_clock::now()+2s)); CHECK(*task.take_result()==26);
    }, parent, std::ref(value), 25, fd);
    CHECK(worker); CHECK(!worker.push([] {std::abort();})); await(worker);
    CHECK(worker.body_result() && **worker.body_result());
    CHECK(worker.process_exit() && *worker.process_exit()); CHECK(worker.process_exit().value()->exit_code==0);
    CHECK(value==17); CHECK(!try_get_worker({.placement=Placement::child}));
    CHECK(worker.stop()); CHECK(worker.body_result() && **worker.body_result());
    {
        std::jthread live([](std::stop_token t) { while (!t.stop_requested()) std::this_thread::sleep_for(1ms); });
        CHECK(worker.start().code==ErrorCode::unsupported_feature);
    }
    await_single_threaded();
    CHECK(worker.start()); await(worker); CHECK(**worker.body_result()); CHECK(worker.stop()); CHECK(worker.remove());
    CHECK(::fcntl(fd, F_GETFD)>=0); CHECK(::close(fd)==0);
    auto failed=create_worker(child, [] {throw 7;}); CHECK(failed); await(failed);
    CHECK(failed.body_result().value()->code==ErrorCode::task_failed);
    CHECK(failed.process_exit().value()->exit_code==1); CHECK(failed.stop()); CHECK(failed.remove());
    auto running=create_worker(child, [] { for (;;) std::this_thread::sleep_for(1ms); });
    CHECK(running); CHECK(try_get_worker({.placement=Placement::child})); CHECK(running.stop());
    CHECK(running.body_result().value()->code==ErrorCode::cancelled);
    CHECK(running.process_exit().value()->signal==SIGTERM); CHECK(running.remove());
    auto host=create_worker(); CHECK(host);
    CHECK(create_worker(child, [] {std::abort();}).status().code==ErrorCode::unsupported_feature);
    auto task=host.push([] {return 8;}); CHECK(task); CHECK(task.wait_until(std::chrono::steady_clock::now()+2s)); CHECK(*task.take_result()==8);
    CHECK(host.stop()); CHECK(host.remove()); CHECK(stop());
}
