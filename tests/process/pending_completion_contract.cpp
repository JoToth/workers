#include "pending_completion.hpp"
#include <array>
#include <barrier>
#include <iostream>
#include <thread>

using namespace Workers::process;
namespace {
struct Pending {
    std::condition_variable cv;
    bool done = false;
    Response response;
};
Response success(std::byte value) { return {{}, 7, {value}}; }
Response failure() { return {{ErrorCode::worker_exited, "stopped"}, 7, {}}; }
bool same(const Response& a, const Response& b) {
    return a.status.code == b.status.code && a.status.diagnostic == b.status.diagnostic &&
           a.id == b.id && a.payload == b.payload;
}
bool first_wins(const Response& first, const Response& second) {
    Pending p;
    const bool accepted = detail::complete_pending_once(p, first);
    const bool repeated = detail::complete_pending_once(p, second);
    return accepted && !repeated && p.done && same(p.response, first);
}
bool concurrent_completion() {
    for (int iteration = 0; iteration < 32; ++iteration) {
        Pending p;
        std::mutex mutex;
        std::barrier gate(2);
        std::array<bool, 2> accepted{};
        const std::array<Response, 2> values{success(std::byte{1}), failure()};
        auto publish = [&](int i) {
            gate.arrive_and_wait();
            std::scoped_lock lock(mutex);
            accepted[i] = detail::complete_pending_once(p, values[i]);
        };
        std::jthread a(publish, 0), b(publish, 1);
        a.join(); b.join();
        if (accepted[0] == accepted[1] || !p.done ||
            !same(p.response, values[accepted[0] ? 0 : 1])) return false;
    }
    return true;
}
} // namespace
int main() {
    if (!first_wins(success(std::byte{1}), success(std::byte{2})) ||
        !first_wins(success(std::byte{1}), failure()) ||
        !first_wins(failure(), success(std::byte{2}))) {
        std::cerr << "FAIL: first terminal result is not immutable\n";
        return 5;
    }
    std::cout << "PASS: first terminal result is immutable\n";
    if (!concurrent_completion()) {
        std::cerr << "FAIL: serialized concurrent completion did not select one result\n";
        return 6;
    }
    std::cout << "PASS: serialized concurrent completion selects one result\n";
}
