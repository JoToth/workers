#include "../../../tests/support/legacy_request_reply_peer.hpp"

#include <chrono>
#include <fstream>
#include <string_view>
#include <sys/prctl.h>
#include <sys/resource.h>

using namespace Workers::process;
using namespace std::chrono;

// A one-slot square service. In cooperative mode job zero models a job
// awaiting an external event; it remains responsive to a cancellation event.
int main(int argc, char** argv) {
    if (argc < 2) return 2;
    const std::string_view mode = argv[1];
    const bool cooperative = mode == "cooperative";
    if ((cooperative && argc != 3) || (!cooperative && (argc != 2 || mode != "policy"))) return 2;
    if (!cooperative) {
        // Observe actual kernel restrictions BEFORE acknowledging READY.
        rlimit limit{};
        if (::getrlimit(RLIMIT_NOFILE, &limit) != 0 || limit.rlim_cur > 64 || limit.rlim_max > 64 ||
            ::prctl(PR_GET_NO_NEW_PRIVS, 0, 0, 0, 0) != 1) return 3;
    }
    LegacyRequestReplyPeer channel({4096, 1});
    if (!channel.start(cooperative ? ChildMode::cooperative_cancellation : ChildMode::basic,
                       steady_clock::now() + seconds(3))) return 4;
    for (;;) {
        auto job = channel.receive(steady_clock::now() + seconds(20));
        if (!job.status) return 5;
        if (job.kind == ChildEventKind::shutdown) return 0;
        if (job.kind != ChildEventKind::request || job.payload.size() != 1) return 6;
        auto n = std::to_integer<unsigned>(job.payload.front());
        if (cooperative && n == 0) {
            // Application-level synchronization only, not a Workers transport.
            // The parent owns the private temporary directory.
            { std::ofstream marker(argv[2]); marker << "accepted\n"; marker.close(); if (!marker) return 7; }
            auto event = channel.receive(steady_clock::now() + seconds(10));
            if (!event.status) return 8;
            if (event.kind == ChildEventKind::shutdown) return 0;
            if (event.kind != ChildEventKind::cancel || event.id != job.id) return 9;
            // Release the application job and send exactly one terminal reply.
            if (!channel.reply(job.id, {}, steady_clock::now() + seconds(3))) return 10;
        } else {
            const unsigned square = n * n;
            ByteBuffer result{std::byte(square & 255), std::byte(square >> 8)};
            if (!channel.reply(job.id, std::move(result), steady_clock::now() + seconds(3))) return 11;
        }
    }
}
