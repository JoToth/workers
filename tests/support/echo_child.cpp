#include "protocol.hpp"
#include <chrono>
#include <cstdlib>
#include <cerrno>
#include <fcntl.h>
#include <string_view>
#include <thread>
#include <csignal>
#include <unistd.h>
#include <filesystem>
#include <vector>
#include <sys/stat.h>

using namespace Workers::process;
int main(int argc, char** argv) {
    constexpr int channel = 3;
    const std::string_view mode = argc > 1 ? argv[1] : "echo";
    if (mode == "no-ready") { std::this_thread::sleep_for(std::chrono::seconds(5)); return 0; }
    if (mode == "bad-ready") { (void)detail::write_frame(channel,{detail::Type::response,0,{}},std::chrono::steady_clock::now()+std::chrono::seconds(1)); return 1; }
    if (mode == "crash") std::abort();
    // Test fixture: deliberately delay READY to prove the supervisor's
    // asynchronous recovery contract does not impose a shorter deadline
    // than the process startup timeout. Not part of production Workers.
    if (mode == "delayed-ready")
        std::this_thread::sleep_for(std::chrono::milliseconds(900));
    // Test-only capability: child must not inherit an unrelated parent fd.
    if (mode == "reject-inherited-fd" &&
        (::fcntl(50, F_GETFD) != -1 || errno != EBADF)) return 7;
    if (!detail::write_frame(channel,{detail::Type::ready,0,{}},std::chrono::steady_clock::now()+std::chrono::seconds(1))) return 2;
    // Test-only modes: exit after READY without any request or shutdown frame.
    if (mode == "exit-after-ready") return 23;
    if (mode == "signal-after-ready") {
        ::kill(::getpid(), SIGKILL);
        return 99;
    }
    // Acceptance fixture: the child withholds all responses until TWO requests
    // have arrived. It then replies in reverse order to verify correlation IDs.
    // A serialized parent cannot complete the first request and must fail RED.
    if (mode == "two-in-flight-reversed") {
        detail::Frame first{}, second{};
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        if (!detail::read_frame(channel, first, 1024*1024, deadline) ||
            first.type != detail::Type::request) return 10;
        if (!detail::read_frame(channel, second, 1024*1024, deadline) ||
            second.type != detail::Type::request) return 11;
        if (first.id == second.id) return 12;
        const auto reply_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        if (!detail::write_frame(channel,
                {detail::Type::response, second.id, std::move(second.payload)}, reply_deadline)) return 13;
        if (!detail::write_frame(channel,
                {detail::Type::response, first.id, std::move(first.payload)}, reply_deadline)) return 14;
        // Continue processing shutdown and any later requests normally.
    }
    for (;;) {
        detail::Frame f{};
        if (!detail::read_frame(channel,f,1024*1024,std::chrono::steady_clock::now()+std::chrono::hours(24))) return 0;
        if (f.type == detail::Type::shutdown) return mode == "ignore-shutdown" ? (std::this_thread::sleep_for(std::chrono::seconds(5)),0) : 0;
        if (f.type != detail::Type::request) return 3;
        if (mode == "previous-response-id") {
            // Fault fixture: send an unsolicited reply for the preceding ID,
            // then a valid reply. An aborted unsent request must not authorize it.
            if (!detail::write_frame(channel,
                    {detail::Type::response, f.id - 1, {}},
                    std::chrono::steady_clock::now()+std::chrono::seconds(1))) return 4;
        }
        if (mode == "unexpected-response-id") {
            // Deliberately violate the correlation contract; the parent must
            // reject the entire channel rather than silently lose the request.
            if (!detail::write_frame(channel,
                    {detail::Type::response, f.id + 100, std::move(f.payload)},
                    std::chrono::steady_clock::now()+std::chrono::seconds(1))) return 4;
            std::this_thread::sleep_for(std::chrono::seconds(2));
            continue;
        }
        if (mode == "report-env" || mode == "report-cwd" || mode == "report-stdio") {
            std::string report;
            if (mode == "report-env") {
                const char* value = std::getenv("WORKERS_PHASE1_PROBE");
                report = value ? value : "<unset>";
            } else if (mode == "report-cwd") {
                report = std::filesystem::current_path().string();
            } else {
                struct stat devnull{};
                if (::stat("/dev/null", &devnull) != 0) return 15;
                for (int fd = 0; fd < 3; ++fd) {
                    struct stat actual{};
                    const bool is_null = ::fstat(fd, &actual) == 0 &&
                        actual.st_dev == devnull.st_dev && actual.st_ino == devnull.st_ino;
                    report.push_back(is_null ? 'N' : '-');
                }
            }
            ByteBuffer bytes;
            bytes.reserve(report.size());
            for (const char ch : report) bytes.push_back(static_cast<std::byte>(ch));
            if (!detail::write_frame(channel,{detail::Type::response,f.id,std::move(bytes)},
                    std::chrono::steady_clock::now()+std::chrono::seconds(1))) return 4;
            continue;
        }
        const bool reply_then_exit = mode == "message-identity-a-crash-on-command" &&
            f.payload == ByteBuffer{std::byte{0xcd}};
        // Identity claims are emitted by the actual child independently of
        // the request bytes; either mode can impersonate the other tag.
        if (mode == "message-identity-a-crash-on-command" &&
            f.payload == ByteBuffer{std::byte{0xcc}}) {
            ::kill(::getpid(), SIGKILL);
            return 99;
        }
        if (mode == "message-identity-a" || mode == "message-identity-b" ||
            mode == "message-identity-a-crash-on-command") {
            // Slice 12 fixture: versioned envelope, independent of host decoder.
            const auto body_size = static_cast<std::uint32_t>(f.payload.size());
            ByteBuffer envelope{mode == "message-identity-b" ? std::byte{2} : std::byte{1}, std::byte{1}};
            for (unsigned shift = 0; shift < 32; shift += 8)
                envelope.push_back(static_cast<std::byte>((body_size >> shift) & 0xffu));
            envelope.insert(envelope.end(), f.payload.begin(), f.payload.end());
            f.payload = std::move(envelope);
        }
        if (mode == "hang") { std::this_thread::sleep_for(std::chrono::seconds(5)); continue; }
        if (!detail::write_frame(channel,{detail::Type::response,f.id,std::move(f.payload)},std::chrono::steady_clock::now()+std::chrono::seconds(1))) return 4;
        if (reply_then_exit) return 23;
    }
}
