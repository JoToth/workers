// Example companion using only the public child-side API.
#include "../tests/support/legacy_request_reply_peer.hpp"

#include <chrono>
#include <utility>
#include <string_view>
#include <thread>

int main(int argc, char** argv) {
    using namespace Workers::process;
    using namespace std::chrono;
    LegacyRequestReplyPeer channel({4096, 64});
    const std::string_view mode = argc > 1 ? argv[1] : "echo";
    if (mode == "delayed-ready")
        std::this_thread::sleep_for(milliseconds(120));
    if (mode == "no-ready") {
        std::this_thread::sleep_for(seconds(2));
        return 0;
    }
    const auto ready_deadline = steady_clock::now() + seconds(2);
    if (!channel.start(ChildMode::basic, ready_deadline)) return 1;
    if (mode == "exit-after-ready") {
        std::this_thread::sleep_for(milliseconds(50));
        return 7;
    }

    for (;;) {
        auto frame = channel.receive(steady_clock::now() + hours(1));
        if (!frame.status) return 2;
        if (frame.kind == ChildEventKind::shutdown) return 0;
        if (frame.kind != ChildEventKind::request) return 3;
        const auto deadline = steady_clock::now() + seconds(2);
        if (!channel.reply(
                frame.id, std::move(frame.payload), deadline)) return 4;
    }
}
