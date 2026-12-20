#include "../../tests/support/legacy_request_reply_peer.hpp"
#include <chrono>
#include <cstdlib>
#include <csignal>
#include <filesystem>
#include <iostream>
#include <thread>
#include <cerrno>
#include <sys/socket.h>
using namespace Workers::process;
using Workers::timeout;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " << #x << '\n'; std::abort(); } } while (false)
// Test-only failure at the real send boundary; no production test hooks.
namespace { thread_local bool fail_send=false; }
extern "C" ssize_t __real_send(int,const void*,size_t,int);
extern "C" ssize_t __wrap_send(int fd,const void* bytes,size_t size,int flags) {
    if (fail_send) { fail_send=false; errno=EPIPE; return -1; }
    return __real_send(fd,bytes,size,flags);
}
int main(int argc, char** argv) {
    if (argc > 1) {
        std::this_thread::sleep_for(80ms);
        LegacyRequestReplyPeer channel;
        if (!channel.start(ChildMode::basic,Clock::now()+2s)) return 1;
        auto message=channel.receive(Clock::now()+3s);
        if (!message.status) return 2;
        if (message.kind==ChildEventKind::request) {
            std::this_thread::sleep_for(80ms);
            if (!channel.reply(message.id,std::move(message.payload),Clock::now()+2s)) return 3;
            message=channel.receive(Clock::now()+3s);
        }
        if (!message.status || message.kind!=ChildEventKind::shutdown) return 4;
        std::this_thread::sleep_for(80ms);
        return 0;
    }
    ProcessSpec spec; spec.legacy_request_reply = true;
    spec.executable=std::filesystem::canonical(argv[0]); spec.arguments={"child"};
    // Legacy values deliberately shorter than the fixture delay. Structured
    // overrides take precedence, and zero/off both disable the time budget.
    spec.startup_timeout=10ms; spec.request_timeout=10ms; spec.shutdown_timeout=10ms;
    spec.timeout.process={.startup=timeout::off,.request=0ms,.shutdown=timeout::off,.reap=timeout::off};
    {
        ProcessWorker worker(spec);
        CHECK(worker.start());
        ByteBuffer payload{std::byte{42}};
        auto response=worker.request(payload);
        CHECK(response.status && response.payload==payload);
        CHECK(worker.shutdown());
        CHECK(worker.exit() && worker.exit()->exit_code==0);
    }
    {
        auto bad=spec; bad.timeout.process.startup=-1ms;
        ProcessWorker worker(bad); CHECK(worker.start().code==ErrorCode::invalid_configuration);
    }
    {
        auto finite=spec; finite.timeout.process.startup=10ms;
        ProcessWorker worker(finite); CHECK(worker.start().code==ErrorCode::startup_timeout); CHECK(worker.exit());
    }
    {
        auto finite=spec; finite.timeout.process.request=10ms;
        ProcessWorker worker(finite); CHECK(worker.start());
        CHECK(worker.request({}).status.code==ErrorCode::request_timeout); CHECK(worker.exit());
    }
    {
        auto finite=spec; finite.timeout.process.shutdown=10ms;
        ProcessWorker worker(finite); CHECK(worker.start());
        CHECK(worker.shutdown().code==ErrorCode::shutdown_timeout); CHECK(worker.exit());
    }
    {
        auto finite=spec; finite.timeout.process.shutdown=10ms;
        finite.timeout.process.termination=500ms; finite.timeout.process.reap=1s;
        ProcessWorker worker(finite); CHECK(worker.start());
        CHECK(worker.shutdown().code==ErrorCode::shutdown_timeout);
        CHECK(worker.exit() && worker.exit()->signal==SIGTERM);
    }
    {
        auto bad=spec; bad.timeout.process.reap=2h;
        ProcessWorker worker(bad); CHECK(worker.start().code==ErrorCode::invalid_configuration);
        CHECK(worker.shutdown().code==ErrorCode::invalid_configuration);
    }
    {
        ProcessWorker worker(spec); CHECK(worker.start());
        CHECK(worker.shutdown_with_escalation(-1ms).code==ErrorCode::invalid_configuration);
        CHECK(worker.shutdown_with_deadlines(0ms,0ms).code==ErrorCode::invalid_configuration);
        CHECK(worker.shutdown_with_escalation(0ms));
    }
    {
        ProcessWorker worker(spec); CHECK(worker.start());
        fail_send=true;
        CHECK(worker.shutdown().code==ErrorCode::transport_error);
        CHECK(!fail_send && worker.exit());
    }

}
