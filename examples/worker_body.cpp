#include <Workers/Workers.hpp>
#include <chrono>
#include <iostream>
#include <string>
#include <thread>

namespace {
void body(int count, const std::string& label) {
    for (int i = 0; i < count; ++i)
        std::cout << label << ": " << i << std::endl;
}

template<class Handle>
bool finish(const Handle& worker) {
    if (!worker) return false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    bool success = false;
    while (std::chrono::steady_clock::now() < deadline) {
        auto result = worker.body_result();
        if (!result) break;
        if (*result) { success = bool(**result); break; }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    const auto stopped = worker.stop();
    const auto removed = stopped ? worker.remove() : stopped;
    return success && stopped && removed;
}
}
int main() {
    // Start process bodies before any host worker or other parent thread.
#if WORKERS_ENABLE_PROCESS_RUNTIME
    if (!finish(Workers::create_worker(
        {.placement = Workers::Placement::child}, body, 3, std::string("process")))) return 1;
    if (!finish(Workers::create_worker(
        {.placement = Workers::Placement::process_group, .processes = 2},
        body, 3, std::string("group member")))) return 2;
#endif
    if (!finish(Workers::create_thread({}, body, 3, std::string("thread")))) return 3;
    return Workers::stop() ? 0 : 4;
}
