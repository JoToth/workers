#include <Workers/Workers.hpp>
#include "../../src/process/body_launch.hpp"
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>
#include <unistd.h>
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
static Status await(const WorkerHandle& worker) {
    auto end=std::chrono::steady_clock::now()+3s;
    while (std::chrono::steady_clock::now()<end) {
        auto result=worker.body_result(); CHECK(result);
        if (*result) return **result;
        std::this_thread::sleep_for(1ms);
    }
    std::abort();
}
int main() {
    char path[]="/tmp/workers-group-XXXXXX";
    CHECK(::mkdtemp(path));
    const std::filesystem::path dir(path);
    const auto parent=::getpid();
    WorkerOptions opts{.placement=Placement::process_group,.processes=2};
    CHECK(!create_worker(opts));
    CHECK(!create_worker(opts, [](std::stop_token) {}));
    {
        std::jthread live([](std::stop_token t) { while (!t.stop_requested()) std::this_thread::sleep_for(1ms); });
        CHECK(create_worker(opts, [] {}).status().code==ErrorCode::unsupported_feature);
    }
    await_single_threaded();
    auto isolated=opts; isolated.isolation=IsolationRequirement::required;
    CHECK(create_worker(isolated, [] {}).status().code==ErrorCode::unsupported_feature);
    auto worker=create_worker(opts, [](pid_t parent, const std::filesystem::path& dir, int value) {
        CHECK(::getpid()!=parent);
        std::ofstream out(dir/std::to_string(::getpid())); out << value; out.close(); CHECK(out);
        // Both children must be alive concurrently: neither can return until
        // the other has created its own file. This is a test observation,
        // not a transport required by the worker implementation.
        const auto limit = std::chrono::steady_clock::now()+2s;
        while (std::chrono::steady_clock::now() < limit) {
            std::size_t count{};
            for (const auto& entry : std::filesystem::directory_iterator(dir)) { (void)entry; ++count; }
            if (count==2) return;
            std::this_thread::sleep_for(1ms);
        }
        CHECK(false);
    }, parent, dir, 42);
    CHECK(worker);
    CHECK(!worker.push([] {}));
    CHECK(await(worker));
    CHECK(!worker.process_exit());
    CHECK(!try_get_worker({.placement=Placement::process_group}));
    std::size_t count{};
    for (const auto& entry: std::filesystem::directory_iterator(dir)) {
        int value{}; std::ifstream in(entry.path()); in >> value; CHECK(value==42); ++count;
    }
    CHECK(count==2);
    CHECK(worker.stop()); CHECK(await(worker));
    std::filesystem::remove_all(dir); std::filesystem::create_directory(dir);
    {
        std::jthread live([](std::stop_token t) { while (!t.stop_requested()) std::this_thread::sleep_for(1ms); });
        CHECK(worker.start().code==ErrorCode::unsupported_feature);
    }
    await_single_threaded();
    CHECK(worker.start()); CHECK(await(worker));
    count=0; for (const auto& entry: std::filesystem::directory_iterator(dir)) { (void)entry; ++count; }
    CHECK(count==2);
    CHECK(worker.stop()); CHECK(worker.remove());
    auto failed=create_worker(opts, [] {throw 7;}); CHECK(failed);
    CHECK(await(failed).code==ErrorCode::task_failed); CHECK(failed.stop()); CHECK(failed.remove());
    auto running=create_worker(opts, [] {for (;;) std::this_thread::sleep_for(1ms);}); CHECK(running);
    CHECK(try_get_worker({.placement=Placement::process_group}));
    CHECK(running.body_result() && !*running.body_result());
    // Parent threads are allowed after the process group has launched; only
    // creating/restarting a fork-body is restricted.
    auto host=create_worker(); CHECK(host);
    auto task=host.push([] {return 8;}); CHECK(task);
    CHECK(task.wait_until(std::chrono::steady_clock::now()+2s)); CHECK(*task.take_result()==8);
    CHECK(running.stop()); CHECK(await(running).code==ErrorCode::cancelled); CHECK(running.remove());
    CHECK(host.stop()); CHECK(host.remove()); CHECK(stop()); std::filesystem::remove_all(dir);
}
