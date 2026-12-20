// Companion using the installed public child-side API.
#include "../../../tests/support/legacy_request_reply_peer.hpp"
#include <chrono>
#include <cstdint>
#include <string_view>
#include <utility>
#include <unistd.h>
int main(int argc, char** argv) {
    using namespace Workers::process;
    using namespace std::chrono;
    LegacyRequestReplyPeer channel({4096, 64});
    unsigned tag = 0;
    if (argc == 2) {
        std::string_view arg(argv[1]);
        if (arg.size() != 1 || arg[0] < '1' || arg[0] > '3') return 2;
        tag = unsigned(arg[0] - '0');
    } else if (argc != 1) return 2;
    if (!channel.start(ChildMode::basic, steady_clock::now() + seconds(2))) return 1;
    for (;;) {
        auto frame = channel.receive(steady_clock::now() + hours(1));
        if (!frame.status) return 2;
        if (frame.kind == ChildEventKind::shutdown) return 0;
        if (frame.kind != ChildEventKind::request) return 3;
        // No argument preserves the original raw echo control.
        if (tag != 0) {
            if (frame.payload.size() != 1) return 3;
            const auto job = std::to_integer<unsigned>(frame.payload[0]);
            if (job == 0) return 7; // controlled unexpected self-exit
            if (job > 13) return 3; // 13 is a separate identity probe
            const auto square = job * job;
            const auto pid = static_cast<std::uint32_t>(::getpid());
            // v1 envelope, 8-byte body: slot, job, LE16 result, LE32 PID.
            frame.payload = {std::byte(tag), std::byte{1}, std::byte{8}, std::byte{0},
                             std::byte{0}, std::byte{0}, std::byte(tag), std::byte(job),
                             std::byte(square & 255), std::byte(square >> 8)};
            for (unsigned i = 0; i < 4; ++i)
                frame.payload.push_back(std::byte((pid >> (8 * i)) & 255));
        }
        if (!channel.reply(frame.id, std::move(frame.payload),
                                 steady_clock::now() + seconds(2))) return 4;
    }
}
