#include "../../tests/support/legacy_request_reply_peer.hpp"
#include <Workers/process/cooperative_process_worker.hpp>
#include <array>
#include <atomic>
#include <cerrno>
#include <cstdarg>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <new>
#include <stdexcept>
#include <string_view>
#include <sys/socket.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <unistd.h>

using namespace Workers::process;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
namespace fs = std::filesystem;
namespace {
// Fault injection applies only to the local test's own socket, never to an
// external process. Each fault is consumed once.
std::atomic<int> send_fault{0};
std::atomic<bool> recv_fault{false}, protect_fault{false};
}
extern "C" ssize_t __real_send(int,const void*,size_t,int);
extern "C" ssize_t __wrap_send(int fd,const void* bytes,size_t length,int flags) {
    const int fault=send_fault.exchange(0);
    if (fault==1) throw std::bad_alloc{};
    if (fault==2) throw std::runtime_error("test send exception");
    return __real_send(fd,bytes,length,flags);
}
extern "C" ssize_t __real_recv(int,void*,size_t,int);
extern "C" ssize_t __wrap_recv(int fd,void* bytes,size_t length,int flags) {
    if (recv_fault.exchange(false)) throw std::runtime_error("test recv exception");
    return __real_recv(fd,bytes,length,flags);
}
extern "C" int __real_fcntl(int,int,...);
extern "C" int __wrap_fcntl(int fd,int cmd,...) {
    if (cmd==F_GETFD || cmd==F_GETFL) return __real_fcntl(fd,cmd);
    // These are the only argument-taking fcntl commands used by this test
    // and its linked process library. The seam is not a general interposer.
    if (cmd!=F_SETFD && cmd!=F_DUPFD_CLOEXEC && cmd!=F_SETFL && cmd!=F_DUPFD) {
        errno=EINVAL; return -1;
    }
    va_list args; va_start(args,cmd); const int value=va_arg(args,int); va_end(args);
    if (cmd==F_SETFD && protect_fault.exchange(false)) { errno=EIO; return -1; }
    return __real_fcntl(fd,cmd,value);
}
namespace {
void require(bool value,const char* message) { if (!value) throw std::runtime_error(message); }
void ok(const Status& status,const char* message) { require(bool(status),message); }
auto deadline() { return Clock::now()+3s; }
const ByteBuffer one{std::byte{1}}, two{std::byte{2}};
struct TempDir {
    fs::path path;
    TempDir() { char name[]="/tmp/workers-child-channel-XXXXXX"; auto* p=::mkdtemp(name); if (!p) throw std::runtime_error("mkdtemp"); path=p; }
    ~TempDir() { std::error_code ec; fs::remove_all(path,ec); }
};
void await(const fs::path& path) {
    const auto limit=deadline();
    while (!fs::exists(path) && Clock::now()<limit) std::this_thread::sleep_for(1ms);
    require(fs::exists(path),"child admission marker missing");
}
// Checkout-only compatibility peer; the parent uses the installed API.
int child(std::string_view mode,const fs::path& marker) {
    LegacyRequestReplyPeer channel({8,2});
    if (!channel.start(mode=="basic" ? ChildMode::basic : ChildMode::cooperative_cancellation,deadline())) return 1;
    for (;;) {
        auto event=channel.receive(deadline());
        if (!event.status) return 2;
        if (event.kind==ChildEventKind::shutdown) return 0;
        if (event.kind==ChildEventKind::cancel) {
            if (!channel.reply(event.id,{},deadline())) return 3;
        } else if (mode!="basic" && event.payload==one) {
            std::ofstream out(marker); out<<'1'; if (!out) return 4;
        } else if (!channel.reply(event.id,std::move(event.payload),deadline())) return 5;
    }
}
ProcessSpec spec_for(const char* mode,const fs::path& marker) {
    ProcessSpec spec; spec.legacy_request_reply = true; spec.executable=fs::canonical("/proc/self/exe"); spec.arguments={"child",mode,marker.string()};
    spec.max_frame_size=8; spec.startup_timeout=3s; spec.request_timeout=3s; spec.shutdown_timeout=1s;
    return spec;
}
void public_basic() {
    TempDir dir; ProcessWorker worker(spec_for("basic",dir.path/"marker"));
    ok(worker.start(),"basic handshake"); const auto answer=worker.request(two);
    require(bool(answer.status) && answer.payload==two,"basic echo");
    ok(worker.shutdown(),"basic shutdown");
    require(worker.exit() && worker.exit()->exit_code==0,"basic exit");
    CooperativeProcessWorker mismatch(spec_for("basic",dir.path/"marker"),{16,16,2,1});
    require(mismatch.start().code==ErrorCode::handshake_failed,"legacy child accepted cooperative start");
    std::cout<<"PASS: legacy basic child, shutdown and legacy capability refusal\n";
}
void public_cooperative() {
    TempDir dir; const auto marker=dir.path/"marker";
    CooperativeProcessWorker worker(spec_for("cooperative",marker),{16,16,2,1});
    ok(worker.start(),"cooperative handshake");
    std::stop_source stop;
    auto held=std::async(std::launch::async,[&]{return worker.request(one,stop.get_token());});
    await(marker);
    const auto independent=worker.request(two);
    require(bool(independent.status) && independent.payload==two,"independent response");
    stop.request_stop(); require(held.get().status.code==ErrorCode::request_cancelled,"cancellation result");
    const auto recovery=worker.request(two);
    require(bool(recovery.status) && recovery.payload==two,"recovery response");
    ok(worker.shutdown(),"cooperative shutdown");
    require(worker.exit() && worker.exit()->exit_code==0,"cooperative exit");
    std::cout<<"PASS: legacy cooperative child, cancellation, independent request and recovery\n";
}
// Test-only local peer: exercise malformed and boundary frames without
// relying on a private header. The legacy peer above does not use this code.
struct Peer {
    int fd{-1};
    Peer() {
        int pair[2]; require(::socketpair(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC,0,pair)==0,"socketpair");
        const int endpoint=::fcntl(pair[0],F_DUPFD_CLOEXEC,10);
        fd=::fcntl(pair[1],F_DUPFD_CLOEXEC,10);
        ::close(pair[0]); ::close(pair[1]);
        require(endpoint>=0 && fd>=0 && ::dup2(endpoint,3)==3,"test endpoint"); ::close(endpoint);
    }
    ~Peer(){ if(fd>=0) ::close(fd); }
    void frame(unsigned type,std::uint64_t id,ByteBuffer payload={}) {
        ByteBuffer data(16); data[0]=std::byte{1}; data[2]=std::byte(type);
        for(unsigned i=0;i<4;++i) data[4+i]=std::byte((payload.size()>>(8*i))&255u);
        for(unsigned i=0;i<8;++i) data[8+i]=std::byte((id>>(8*i))&255u);
        data.insert(data.end(),payload.begin(),payload.end());
        require(::send(fd,data.data(),data.size(),MSG_NOSIGNAL)==static_cast<ssize_t>(data.size()),"test frame write");
    }
    void read(unsigned type,std::uint64_t id,std::size_t length) {
        ByteBuffer data(16+length); require(::recv(fd,data.data(),data.size(),MSG_WAITALL)==static_cast<ssize_t>(data.size()),"test reply read");
        require(data[0]==std::byte{1} && data[2]==std::byte(type) && data[4]==std::byte(length),"test reply header");
        for(unsigned i=0;i<8;++i) require(data[8+i]==std::byte((id>>(8*i))&255u),"test reply id");
    }
    void eof(){std::byte b{}; const auto n=::recv(fd,&b,1,0); require(n==0 || (n<0 && errno==ECONNRESET),"test endpoint not retired");}
};
void start(LegacyRequestReplyPeer& channel,Peer& peer,ChildMode mode=ChildMode::cooperative_cancellation) {
    ok(channel.start(mode,deadline()),"local channel start"); peer.read(1,0,mode==ChildMode::basic?0:1);
    const auto flags=::fcntl(3,F_GETFD); require(flags>=0 && (flags&FD_CLOEXEC)!=0,"endpoint not close-on-exec");
}
void boundaries() {
    Peer peer; LegacyRequestReplyPeer channel({2,2});
    require(channel.receive(deadline()).status.code==ErrorCode::transport_error,"receive before start");
    require(channel.reply(1,{},deadline()).code==ErrorCode::transport_error,"reply before start");
    start(channel,peer);
    require(channel.start(ChildMode::basic,deadline()).code==ErrorCode::invalid_configuration,"repeat start");
    peer.frame(2,7,two); peer.frame(2,2,{});
    require(channel.receive(deadline()).id==7 && channel.receive(deadline()).id==2,"out of order request IDs");
    require(channel.reply(7,ByteBuffer(3),deadline()).code==ErrorCode::resource_limit,"oversized reply");
    require(channel.reply(99,{},deadline()).code==ErrorCode::invalid_configuration,"unknown reply ID");
    ok(channel.reply(7,two,deadline()),"first reply"); peer.read(3,7,1);
    require(channel.reply(7,{},deadline()).code==ErrorCode::invalid_configuration,"duplicate reply");
    peer.frame(5,7); peer.frame(5,2);
    const auto cancel=channel.receive(deadline()); require(bool(cancel.status)&&cancel.kind==ChildEventKind::cancel&&cancel.id==2,"late cancel ignored and live cancel delivered");
    ok(channel.reply(2,{},deadline()),"cancel terminal reply"); peer.read(3,2,0);
    peer.frame(2,9,two); require(channel.receive(deadline()).id==9,"capacity recovery");
    peer.frame(4,0); const auto shutdown=channel.receive(deadline()); require(bool(shutdown.status)&&shutdown.kind==ChildEventKind::shutdown,"shutdown event"); peer.eof();
    require(channel.receive(deadline()).status.code==ErrorCode::transport_error,"receive after shutdown");
}
void capacity() {
    Peer peer; LegacyRequestReplyPeer channel({2,1}); start(channel,peer);
    peer.frame(2,1); peer.frame(2,2); require(channel.receive(deadline()).kind==ChildEventKind::request,"first request");
    require(channel.receive(deadline()).status.code==ErrorCode::resource_limit,"pending bound"); peer.eof();
}
void malformed(unsigned type,std::uint64_t id,ByteBuffer payload,ErrorCode expected,bool duplicate=false,ChildMode mode=ChildMode::cooperative_cancellation) {
    Peer peer; LegacyRequestReplyPeer channel({2,2}); start(channel,peer,mode);
    if(duplicate){peer.frame(2,id); require(channel.receive(deadline()).kind==ChildEventKind::request,"initial request");}
    peer.frame(type,id,std::move(payload)); require(channel.receive(deadline()).status.code==expected,"malformed frame accepted"); peer.eof();
}
void invalid_config() {
    Peer peer;
    for(const auto limits : {LegacyRequestReplyPeerLimits{0,1},LegacyRequestReplyPeerLimits{2,0},LegacyRequestReplyPeerLimits{2,65537}}) {
        LegacyRequestReplyPeer channel(limits); require(channel.start(ChildMode::basic,deadline()).code==ErrorCode::invalid_configuration,"invalid limits");
    }
    LegacyRequestReplyPeer invalid_mode({2,1}); require(invalid_mode.start(static_cast<ChildMode>(8),deadline()).code==ErrorCode::invalid_configuration,"invalid mode");
    ::close(3); LegacyRequestReplyPeer absent; require(absent.start(ChildMode::basic,deadline()).code==ErrorCode::transport_error,"absent endpoint"); peer.eof();
}
void protection_failure() {
    Peer peer; LegacyRequestReplyPeer channel; protect_fault=true;
    require(channel.start(ChildMode::basic,deadline()).code==ErrorCode::transport_error,"CLOEXEC failure"); peer.eof();
}
void startup_failure(int fault) {
    Peer peer; LegacyRequestReplyPeer channel; send_fault=fault;
    if(fault==2) {
        bool caught=false; try {(void)channel.start(ChildMode::basic,deadline());} catch(const std::runtime_error&){caught=true;} require(caught,"start exception");
    } else {
        const auto status=channel.start(ChildMode::basic,fault==0?Clock::now():deadline());
        require(status.code==(fault==1?ErrorCode::resource_limit:ErrorCode::request_timeout),"start failure status");
    }
    peer.eof();
}
void receive_failure(bool exception) {
    Peer peer; LegacyRequestReplyPeer channel; start(channel,peer);
    if(exception) {
        peer.frame(2,1); recv_fault=true; bool caught=false;
        try {(void)channel.receive(deadline());} catch(const std::runtime_error&){caught=true;} require(caught,"receive exception");
        // Unread data on the retired socket may produce ECONNRESET, so verify
        // the descriptor itself was closed, not a particular peer errno.
        require(::fcntl(3,F_GETFD)==-1 && errno==EBADF,"receive exception endpoint still open");
    } else {
        require(channel.receive(Clock::now()).status.code==ErrorCode::request_timeout,"receive deadline"); peer.eof();
    }
}
void reply_failure(bool exception) {
    Peer peer; LegacyRequestReplyPeer channel; start(channel,peer); peer.frame(2,1); require(channel.receive(deadline()).id==1,"reply request");
    if(exception) {
        send_fault=2; bool caught=false; try {(void)channel.reply(1,{},deadline());} catch(const std::runtime_error&){caught=true;} require(caught,"reply exception");
    } else require(channel.reply(1,{},Clock::now()).code==ErrorCode::request_timeout,"reply deadline");
    peer.eof();
}
void destructor_closes() { Peer peer; { LegacyRequestReplyPeer channel; start(channel,peer); } peer.eof(); }
// Fork only in the test, before any worker threads exist. Each fixture owns
// its descriptor 3 and cannot disturb the caller's descriptors.
template<class F> void isolated(F fn) {
    const auto pid=::fork(); require(pid>=0,"test fork");
    if(pid==0){::alarm(8); try{fn(); std::exit(0);}catch(const std::exception& e){std::cerr<<"FAIL: "<<e.what()<<'\n'; std::exit(1);}}
    int status{}; pid_t result; do{result=::waitpid(pid,&status,0);}while(result<0 && errno==EINTR);
    require(result==pid && WIFEXITED(status) && WEXITSTATUS(status)==0,"isolated child-channel contract failed");
}
void local_contracts() {
    isolated(boundaries); isolated(capacity);
    isolated([]{malformed(2,1,{},ErrorCode::protocol_error,true);});
    isolated([]{malformed(2,0,{},ErrorCode::protocol_error);});
    isolated([]{malformed(2,1,ByteBuffer(3),ErrorCode::resource_limit);});
    isolated([]{malformed(5,1,one,ErrorCode::protocol_error);});
    isolated([]{malformed(5,1,{},ErrorCode::protocol_error,false,ChildMode::basic);});
    isolated([]{malformed(4,1,{},ErrorCode::protocol_error);});
    isolated([]{malformed(3,1,{},ErrorCode::protocol_error);});
    std::cout<<"PASS: child bounds, correlation, late cancel and malformed frames\n";
    std::cout.flush();
    isolated(invalid_config); isolated(protection_failure);
    for(int fault : {0,1,2}) isolated([fault]{startup_failure(fault);});
    for(bool exception : {false,true}) { isolated([exception]{receive_failure(exception);}); isolated([exception]{reply_failure(exception);}); }
    isolated(destructor_closes);
    std::cout<<"PASS: child startup, transfer failure, deadline and descriptor cleanup\n";
}
} // namespace
int main(int argc,char** argv) {
    if(argc==4 && std::string_view(argv[1])=="child") return child(argv[2],argv[3]);
    try { local_contracts(); public_basic(); public_cooperative(); return 0; }
    catch(const std::exception& e){std::cerr<<"FAIL: "<<e.what()<<'\n';return 1;}
}
