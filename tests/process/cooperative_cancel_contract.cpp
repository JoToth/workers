#include <Workers/process/cooperative_process_worker.hpp>
#include "protocol.hpp"
#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <sys/socket.h>
#include <poll.h>
#include <unistd.h>

using namespace Workers::process;
using namespace std::chrono_literals;
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
namespace {
// This linker seam is present only in this test executable. Inject one
// exception into the CANCEL header write, never into production code.
std::atomic<bool> throw_cancel_write{false};
std::atomic<unsigned> cancel_write_injections{0};
// A test-only rendezvous after the real CANCEL header is sent, before
// the requesting thread can finish control-frame handling.
std::atomic<bool> pause_cancel_write{false};
std::atomic<bool> cancel_write_paused{false};
std::atomic<bool> resume_cancel_write{false};
std::atomic<bool> cancel_pause_timed_out{false};
}
extern "C" ssize_t __real_send(int,const void*,size_t,int);
extern "C" ssize_t __wrap_send(int fd,const void* bytes,size_t length,int flags) {
    const auto* data=static_cast<const std::byte*>(bytes);
    const bool cancel_header=length==detail::header_size && data[0]==std::byte{1} && data[1]==std::byte{0} &&
        data[2]==std::byte{5} && data[3]==std::byte{0};
    if (cancel_header && throw_cancel_write.exchange(false)) {
        cancel_write_injections.fetch_add(1);
        throw std::runtime_error("injected cancellation write exception");
    }
    const auto result=__real_send(fd,bytes,length,flags);
    if (cancel_header && result==static_cast<ssize_t>(length) && pause_cancel_write.exchange(false)) {
        cancel_write_paused.store(true);
        const auto deadline=Clock::now()+4s;
        while (!resume_cancel_write.load() && Clock::now()<deadline)
            std::this_thread::sleep_for(1ms);
        if (!resume_cancel_write.load()) cancel_pause_timed_out.store(true);
    }
    return result;
}
namespace {
struct TempDir {
    fs::path path;
    TempDir() {
        char name[] = "/tmp/workers-cooperative-cancel-XXXXXX";
        if (!::mkdtemp(name)) throw std::runtime_error("mkdtemp failed");
        path = name;
    }
    ~TempDir() { std::error_code ec; fs::remove_all(path, ec); }
};
void require(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
void mark(const fs::path& path) {
    std::ofstream file(path); file.put('1');
    if (!file) throw std::runtime_error("marker write failed");
}
void await(const fs::path& path) {
    const auto deadline = Clock::now()+3s;
    while (!fs::exists(path) && Clock::now()<deadline) std::this_thread::sleep_for(1ms);
    require(fs::exists(path), "child observation missing");
}
ProcessSpec spec_for(const TempDir& dir, const char* mode) {
    ProcessSpec spec; spec.legacy_request_reply = true;
    spec.executable=fs::canonical("/proc/self/exe");
    spec.arguments={"child",mode,dir.path.string()};
    spec.max_frame_size=8;
    spec.startup_timeout=3s;
    spec.request_timeout=2s;
    spec.shutdown_timeout=1s;
    return spec;
}
constexpr IpcLimits two_slots{16,16,2,1};
constexpr IpcLimits one_slot{8,8,1,1};
const ByteBuffer payload{std::byte{42}};
int child(const std::string& mode,const fs::path& dir) {
    ByteBuffer capabilities;
    if (mode!="legacy") capabilities.push_back(mode=="unknown" ? std::byte{2}:detail::cooperative_ready);
    if (!detail::write_frame(3,{detail::Type::ready,0,capabilities},Clock::now()+3s)) return 1;
    const bool blocked_writer=mode=="blocked-writer";
    if (blocked_writer) {
        pollfd pfd{3,POLLIN,0};
        if (::poll(&pfd,1,3000)<=0) return 7;
        mark(dir/"writer-active");
        await(dir/"release");
    }
    std::optional<detail::Frame> held, peer;
    for (;;) {
        detail::Frame frame{};
        if (!detail::read_frame(3,frame,blocked_writer ? 8u*1024u*1024u : 8u,Clock::now()+8s)) return 2;
        if (frame.type==detail::Type::shutdown) return 0;
        if (frame.type==detail::Type::request) {
            mark(dir/("received-"+std::to_string(frame.id)));
            if (mode=="closed-read") {
                if (::shutdown(3,SHUT_RD)!=0) return 8;
                mark(dir/"read-closed");
                std::this_thread::sleep_for(5s);
                return 0;
            }
            if (blocked_writer) frame.payload.clear();
            if (frame.id==1 && mode=="race") {
                await(dir/"release");
            } else if (frame.id==1 && (mode=="hold" || mode=="delay" || mode=="duplicate" || mode=="early-reply")) {
                held=std::move(frame); continue;
            } else if (frame.id==2 && mode=="early-reply") {
                peer=std::move(frame); continue;
            }
            if (!detail::write_frame(3,{detail::Type::response,frame.id,frame.payload},Clock::now()+3s)) return 3;
            continue;
        }
        if (frame.type!=detail::Type::cancel || frame.id==0 || !frame.payload.empty()) return 4;
        mark(dir/("cancel-"+std::to_string(frame.id)));
        // A completion can race with the control frame. Unknown/retired IDs
        // have no effect and never receive a second reply.
        if (!held || frame.id!=held->id) continue;
        if (mode=="delay") await(dir/"release");
        if (!detail::write_frame(3,{detail::Type::response,held->id,{}},Clock::now()+3s)) return 5;
        if (mode=="duplicate" && !detail::write_frame(3,{detail::Type::response,held->id,{}},Clock::now()+3s)) return 6;
        if (mode=="early-reply") {
            if (!peer || !detail::write_frame(3,{detail::Type::response,peer->id,peer->payload},Clock::now()+3s)) return 9;
            peer.reset();
        }
        held.reset();
    }
}
void success(const Response& r,std::uint64_t id) { require(r.status && r.id==id && r.payload==payload,"successful result/correlation mismatch"); }
void cancelled(const Response& r,std::uint64_t id) { require(r.status.code==ErrorCode::request_cancelled && r.id==id && r.payload.empty(),"cancellation result/correlation mismatch"); }
void running(CooperativeProcessWorker& w) { require(w.state()==State::running && !w.exit(),"cooperative cancellation retired worker"); }
void negotiation() {
    for (const char* mode:{"legacy","unknown"}) {
        TempDir dir; CooperativeProcessWorker w(spec_for(dir,mode),two_slots);
        require(w.start().code==ErrorCode::handshake_failed && w.state()==State::failed && w.exit().has_value(),"missing/unknown capability accepted");
        require(!fs::exists(dir.path/"received-1"),"request sent after refused READY");
    }
    {
        TempDir dir; ConfiguredProcessWorker old(spec_for(dir,"echo"),two_slots);
        require(old.start().code==ErrorCode::handshake_failed,"legacy API accepted extended READY");
    }
    {
        TempDir dir; ConfiguredProcessWorker old(spec_for(dir,"legacy"),two_slots);
        require(bool(old.start()),"legacy READY no longer works");
        success(old.request(payload),1); require(bool(old.shutdown()),"legacy shutdown failed");
    }
}
void precancel() {
    TempDir dir; CooperativeProcessWorker w(spec_for(dir,"echo"),one_slot);
    require(bool(w.start()),"start failed");
    std::stop_source stop; stop.request_stop();
    cancelled(w.request(payload,stop.get_token()),0);
    require(!fs::exists(dir.path/"received-1"),"pre-cancel transmitted request");
    success(w.request(payload),1); require(bool(w.shutdown()),"shutdown failed");
}
void admitted_and_peer() {
    TempDir dir; CooperativeProcessWorker w(spec_for(dir,"hold"),two_slots);
    require(bool(w.start()),"start failed");
    std::stop_source stop;
    auto f=std::async(std::launch::async,[&]{return w.request(payload,stop.get_token());});
    await(dir.path/"received-1");
    success(w.request(payload),2);
    stop.request_stop(); cancelled(f.get(),1);
    running(w); await(dir.path/"cancel-1");
    success(w.request(payload),3); require(bool(w.shutdown()),"shutdown failed");
}
void retained_slot() {
    TempDir dir; CooperativeProcessWorker w(spec_for(dir,"delay"),one_slot);
    require(bool(w.start()),"start failed");
    std::stop_source stop;
    auto f=std::async(std::launch::async,[&]{return w.request(payload,stop.get_token());});
    await(dir.path/"received-1"); stop.request_stop(); cancelled(f.get(),1);
    await(dir.path/"cancel-1"); running(w);
    auto refused=w.request(payload);
    require(refused.status.code==ErrorCode::resource_limit && refused.id==0,"cancelled operation lost reservation");
    require(!fs::exists(dir.path/"received-2"),"refused work transmitted");
    mark(dir.path/"release");
    const auto deadline=Clock::now()+2s;
    do {
        auto r=w.request(payload);
        if (r.status.code!=ErrorCode::resource_limit) { success(r,2); require(bool(w.shutdown()),"shutdown failed"); return; }
        std::this_thread::sleep_for(1ms);
    } while (Clock::now()<deadline);
    throw std::runtime_error("terminal peer response did not release slot");
}
void completion_race() {
    for (int i=0;i<16;++i) {
        TempDir dir; CooperativeProcessWorker w(spec_for(dir,"race"),two_slots);
        require(bool(w.start()),"start failed"); std::stop_source stop;
        auto f=std::async(std::launch::async,[&]{return w.request(payload,stop.get_token());});
        await(dir.path/"received-1");
        std::jthread release([&]{mark(dir.path/"release");});
        stop.request_stop(); release.join();
        auto result=f.get();
        if (result.status) success(result,1); else cancelled(result,1);
        running(w); success(w.request(payload),2); require(bool(w.shutdown()),"shutdown failed");
    }
}
void reply_before_collection() {
    TempDir dir; auto spec=spec_for(dir,"early-reply");
    spec.request_timeout=8s;
    CooperativeProcessWorker w(std::move(spec),two_slots);
    require(bool(w.start()),"start failed"); std::stop_source stop;
    auto f=std::async(std::launch::async,[&]{return w.request(payload,stop.get_token());});
    await(dir.path/"received-1");
    auto peer=std::async(std::launch::async,[&]{return w.request(payload);});
    await(dir.path/"received-2");
    resume_cancel_write.store(false);
    cancel_write_paused.store(false);
    cancel_pause_timed_out.store(false);
    pause_cancel_write.store(true);
    stop.request_stop();
    // The single receiver must consume reply 1 before publishing reply 2.
    // The wrapper holds the CANCEL writer until the independent caller has
    // collected reply 2. Thus reply 1 precedes cancellation collection.
    const bool peer_ready=peer.wait_for(3s)==std::future_status::ready;
    const bool cancel_still_pending=f.wait_for(0s)!=std::future_status::ready;
    resume_cancel_write.store(true); // release before any assertion can throw
    auto first=f.get(); auto second=peer.get();
    pause_cancel_write.store(false);
    require(peer_ready && cancel_still_pending && cancel_write_paused.load() && !cancel_pause_timed_out.load(),
            "required reply-before-collection ordering not observed");
    cancelled(first,1); success(second,2); running(w);
    success(w.request(payload),3); require(bool(w.shutdown()),"shutdown failed");
}
void duplicate_response() {
    TempDir dir; CooperativeProcessWorker w(spec_for(dir,"duplicate"),two_slots);
    require(bool(w.start()),"start failed"); std::stop_source stop;
    auto f=std::async(std::launch::async,[&]{return w.request(payload,stop.get_token());});
    await(dir.path/"received-1"); stop.request_stop(); cancelled(f.get(),1);
    const auto deadline=Clock::now()+2s;
    while (w.state()==State::running && Clock::now()<deadline) std::this_thread::sleep_for(1ms);
    require(w.state()!=State::running && w.exit().has_value(),"duplicate terminal reply was accepted");
    require(bool(w.shutdown()),"cleanup failed");
}
void shutdown_race() {
    for (int i=0;i<8;++i) {
        TempDir dir; CooperativeProcessWorker w(spec_for(dir,"hold"),two_slots);
        require(bool(w.start()),"start failed"); std::stop_source stop;
        auto f=std::async(std::launch::async,[&]{return w.request(payload,stop.get_token());});
        await(dir.path/"received-1");
        auto shutdown=std::async(std::launch::async,[&]{return w.shutdown();});
        stop.request_stop();
        auto result=f.get();
        if (result.status.code==ErrorCode::request_cancelled) cancelled(result,1);
        else require(result.status.code==ErrorCode::worker_exited && result.id==1,"invalid shutdown race result");
        require(bool(shutdown.get()) && w.exit().has_value(),"concurrent shutdown failed");
    }
}
void control_failure() {
    TempDir dir; CooperativeProcessWorker w(spec_for(dir,"closed-read"),two_slots);
    require(bool(w.start()),"start failed"); std::stop_source stop;
    auto f=std::async(std::launch::async,[&]{return w.request(payload,stop.get_token());});
    await(dir.path/"read-closed"); stop.request_stop(); cancelled(f.get(),1);
    require(w.state()==State::killed && w.exit().has_value(),"failed cancellation write did not retire/reap worker");
    require(bool(w.shutdown()),"cleanup failed");
}
void control_exception() {
    TempDir dir; CooperativeProcessWorker w(spec_for(dir,"hold"),two_slots);
    require(bool(w.start()),"start failed"); std::stop_source stop;
    auto f=std::async(std::launch::async,[&]{return w.request(payload,stop.get_token());});
    await(dir.path/"received-1");
    cancel_write_injections.store(0); throw_cancel_write.store(true);
    stop.request_stop(); auto result=f.get(); throw_cancel_write.store(false);
    cancelled(result,1);
    require(cancel_write_injections.load()==1,"cancellation write exception was not injected");
    require(w.state()==State::killed && w.exit().has_value(),"exception did not retire/reap worker");
    require(bool(w.shutdown()),"cleanup failed");
}
void writer_shutdown() {
    constexpr std::size_t large=8u*1024u*1024u;
    for (bool drain:{true,false}) {
        TempDir dir; auto spec=spec_for(dir,"blocked-writer");
        spec.max_frame_size=large; spec.request_timeout=4s; spec.shutdown_timeout=drain ? 2s : 250ms;
        CooperativeProcessWorker w(std::move(spec),IpcLimits{large*2,large*2,2,1});
        require(bool(w.start()),"start failed");
        ByteBuffer data(large,std::byte{1});
        auto f=std::async(std::launch::async,[&]{return w.request(data);});
        await(dir.path/"writer-active");
        auto stopping=std::async(std::launch::async,[&]{return w.shutdown();});
        if (drain) {
            const auto deadline=Clock::now()+1s;
            while (w.state()==State::running && Clock::now()<deadline) std::this_thread::sleep_for(1ms);
            require(w.state()==State::stopping,"shutdown did not close admission before waiting for writer");
            require(w.request(payload).status.code==ErrorCode::worker_exited,"shutdown admitted new work");
            mark(dir.path/"release");
        }
        auto status=stopping.get(); auto result=f.get();
        require(result.status.code==ErrorCode::worker_exited && result.id==1,"writer shutdown terminal result mismatch");
        if (drain) {
            require(status && w.exit().has_value() && w.exit()->exit_code==0,"serialized graceful shutdown failed");
        } else {
            require(status.code==ErrorCode::shutdown_timeout && w.exit().has_value(),"busy writer did not time out and reap");
        }
    }
}
void frame_validation() {
    for (const auto& frame:std::array<detail::Frame,3>{{
            {detail::Type::cancel,1,{}},{detail::Type::cancel,0,{}},{detail::Type::cancel,1,{std::byte{7}}}}}) {
        int sockets[2]; require(::socketpair(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC,0,sockets)==0,"socketpair failed");
        const auto written=detail::write_frame(sockets[0],frame,Clock::now()+1s);
        detail::Frame decoded{}; const auto read=detail::read_frame(sockets[1],decoded,8,Clock::now()+1s);
        ::close(sockets[0]); ::close(sockets[1]);
        require(bool(written),"fixture write failed");
        if (frame.id==0 || !frame.payload.empty()) require(read.code==ErrorCode::protocol_error,"malformed cancellation accepted");
        else require(read && decoded.id==frame.id && decoded.type==detail::Type::cancel && decoded.payload.empty(),"valid cancellation rejected");
    }
}
}
int main(int argc,char** argv) {
    try {
        if (argc==4 && std::string(argv[1])=="child") return child(argv[2],argv[3]);
        int failures=0;
        auto run=[&](const char* name,auto test){
            if (argc==2 && std::string(argv[1])!=name) return;
            try { test(); std::cout<<"PASS: "<<name<<'\n'; }
            catch (const std::exception& e) { ++failures; std::cerr<<"FAIL: "<<name<<": "<<e.what()<<'\n'; }
        };
        run("capability negotiation and legacy refusal",negotiation);
        run("pre-cancel no admission",precancel);
        run("admitted cancellation and independent peer",admitted_and_peer);
        run("bounded cancellation reservation and recovery",retained_slot);
        run("completion and cooperative cancellation race",completion_race);
        run("reply before cancellation collection",reply_before_collection);
        run("duplicate terminal reply rejected",duplicate_response);
        run("shutdown and cooperative cancellation race",shutdown_race);
        run("cancellation frame validation",frame_validation);
        run("control write failure retires worker",control_failure);
        run("control write exception retires worker",control_exception);
        run("shutdown serializes and bounds active writer",writer_shutdown);
        return failures?5:0;
    } catch (const std::exception& e) { std::cerr<<"ERROR: "<<e.what()<<'\n'; return 1; }
}
