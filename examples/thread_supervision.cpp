// A task pool can supervise application threads without consuming task lanes.
#include <Workers/Workers.hpp>
#include <atomic>
#include <chrono>
#include <functional>
#include <iostream>
#include <thread>

int main() {
    using namespace Workers;
    using namespace std::chrono_literals;
    std::atomic<bool> dispatcher_done{}, listener_done{};
    // Keep application state alive until all managed threads have stopped,
    // including on early return.
    struct Cleanup { ~Cleanup() { (void)Workers::stop(); } } cleanup;
    auto pool = create_pool({.lanes = 2});
    if (!pool) return 1;
    auto body = [](std::stop_token token, std::atomic<bool>& done) {
        while (!token.stop_requested()) std::this_thread::sleep_for(1ms);
        done = true;
    };
    auto dispatcher = pool.create_thread({}, body, std::ref(dispatcher_done));
    auto listener = create_thread({}, body, std::ref(listener_done));
    if (!dispatcher || !listener || !pool.add(listener, {.stop_with_pool = false})) return 2;
    auto counts = pool.thread_counts();
    if (!counts || counts->owned != 3 || counts->handled != 1) return 3;
    auto task = pool.push([] { return 42; });
    if (!task || !task.wait_until(std::chrono::steady_clock::now() + 3s)) return 4;
    auto result = task.take_result();
    if (!result || *result != 42) return 5;
    if (!pool.stop() || !dispatcher_done || listener_done) return 6;
    if (!pool.remove() || !listener.stop() || !listener_done || !listener.remove()) return 7;
    std::cout << "2 task lanes, 1 owned application thread, 1 handled thread; independent stop verified\n";
    return Workers::stop() ? 0 : 8;
}
