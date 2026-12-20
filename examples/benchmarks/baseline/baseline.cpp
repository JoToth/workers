#include <Workers/queue/mpmc_queue.hpp>
#include <Workers/worker/thread_pool.hpp>
#include <Workers/runtime/process_message_admission.hpp>
#include <Workers/runtime/tls_authenticated_channel.hpp>
#include <openssl/crypto.h>
#include <arpa/inet.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstddef>
#include <filesystem>
#include <future>
#include <iostream>
#include <memory>
#include <string>
#include <stdexcept>
#include <vector>

namespace {
using namespace Workers::runtime;
using namespace Workers::process;
using Workers::Queue::Message;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
constexpr unsigned repetitions=3, warmup=100, samples=1000;
void check(bool ok, const char* msg) { if (!ok) throw std::runtime_error(msg); }
long long nanos(Clock::duration d) { return std::chrono::duration_cast<std::chrono::nanoseconds>(d).count(); }
// Store timings before output: filesystem/terminal I/O is outside each batch.
template<class Op> void measure(const char* name, unsigned bytes, unsigned rep, Op op,
                                unsigned warm=warmup, unsigned count=samples) {
    for (unsigned i=0;i<warm;++i) op();
    std::vector<long long> times; times.reserve(count);
    const auto batch=Clock::now();
    for (unsigned i=0;i<count;++i) {
        const auto start=Clock::now(); op();
        times.push_back(std::max(1LL,nanos(Clock::now()-start)));
    }
    const auto elapsed=std::max(1LL,nanos(Clock::now()-batch));
    std::cout << "batch\t" << name << '\t' << bytes << '\t' << rep << '\t' << warm << '\t' << count << '\t' << elapsed << '\n';
    for (unsigned i=0;i<count;++i)
        std::cout << "sample\t" << name << '\t' << bytes << '\t' << rep << '\t' << i+1 << '\t' << times[i] << '\n';
    std::cout.flush();
    check(static_cast<bool>(std::cout),"sample output failed");
}
struct Logical {
    DomainTree tree;
    DomainHandle sender=tree.create_child(tree.root()).value();
    DomainHandle target=tree.create_child(tree.root()).value();
    WorkerHandle worker=tree.attach_worker(sender).value();
    std::vector<MessageRoute> routes{{sender,target}};
    MessageIdentity identity{sender,worker};
};
struct Fd {
    int fd;
    explicit Fd(int value):fd(value) {check(fd>=0,"socket creation failed");}
    ~Fd(){::close(fd);}
    Fd(const Fd&)=delete;
    Fd& operator=(const Fd&)=delete;
};
struct TcpPair {
    Fd listener{::socket(AF_INET,SOCK_STREAM|SOCK_CLOEXEC,0)};
    Fd client{::socket(AF_INET,SOCK_STREAM|SOCK_CLOEXEC,0)};
    Fd server{connect_pair()};
    int connect_pair() {
        sockaddr_in addr{}; addr.sin_family=AF_INET; addr.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
        check(::bind(listener.fd,reinterpret_cast<sockaddr*>(&addr),sizeof(addr))==0,"bind failed");
        check(::listen(listener.fd,1)==0,"listen failed");
        socklen_t len=sizeof(addr);
        check(::getsockname(listener.fd,reinterpret_cast<sockaddr*>(&addr),&len)==0,"getsockname failed");
        check(::connect(client.fd,reinterpret_cast<sockaddr*>(&addr),sizeof(addr))==0,"connect failed");
        return ::accept4(listener.fd,nullptr,nullptr,SOCK_CLOEXEC);
    }
    TcpPair(){const int yes=1; for(int fd:{client.fd,server.fd})
        check(::setsockopt(fd,IPPROTO_TCP,TCP_NODELAY,&yes,sizeof(yes))==0,"TCP_NODELAY failed");}
};
TlsChannelOptions options(const std::filesystem::path& dir, bool client) {
    const std::string role=client?"client":"server";
    return {(dir/"workers-test-root.pem").string(),(dir/(role+".pem")).string(),
        (dir/(role+".key.pem")).string(),client?"server.example.test":"client.example.test",
        (dir/"root.crl.pem").string()};
}
struct TlsPair {
    TcpPair sockets;
    std::unique_ptr<TlsAuthenticatedChannel> client, server;
    explicit TlsPair(const std::filesystem::path& dir) {
        auto server_opts=options(dir,false), client_opts=options(dir,true);
        auto future=std::async(std::launch::async,[&]{return TlsAuthenticatedChannel::authenticate(sockets.server.fd,TlsChannelRole::server,server_opts);});
        client=TlsAuthenticatedChannel::authenticate(sockets.client.fd,TlsChannelRole::client,client_opts);
        server=future.get();
        check(client && server,"mTLS handshake failed");
        check(client->identity().peer=="server.example.test" && server->identity().peer=="client.example.test","TLS identity mismatch");
    }
};
ProcessSpec spec(const char* child, const char* mode) {
    ProcessSpec s; s.legacy_request_reply = true; s.executable=child; s.arguments={mode}; return s;
}
void run(unsigned size, unsigned rep, const char* child, const std::filesystem::path& certs,
         Workers::Worker::ThreadPool& threads) {
    Message msg{"bench",std::vector<std::uint8_t>(size)};
    for(unsigned i=0;i<size;++i) msg.body[i]=static_cast<std::uint8_t>(i%251);
    ByteBuffer request(size); std::transform(msg.body.begin(),msg.body.end(),request.begin(),[](auto b){return std::byte{b};});
    const auto verify=[&](const Message& actual){check(actual.topic==msg.topic && actual.body==msg.body,"message mismatch");};
    {
        Workers::Queue::BlockingQueue<Message> q;
        measure("blocking_queue",size,rep,[&]{ Message actual; check(q.push(msg) && q.try_pop(actual),"queue operation failed"); verify(actual); });
    }
    measure("threadpool_roundtrip",size,rep,[&]{
        auto done=std::make_shared<std::promise<Message>>(); auto result=done->get_future();
        check(threads.submit([done, copy=msg]() mutable {done->set_value(std::move(copy));}),"submit failed");
        check(result.wait_for(2s)==std::future_status::ready,"task timeout"); verify(result.get());
    });
    Logical f;
    MessageAdmission admission(f.tree,f.routes);
    measure("policy_dispatch",size,rep,[&]{unsigned calls=0; check(admission.deliver(f.sender,f.worker,f.target,msg,[&](const auto& actual){++calls;verify(actual);}),"policy denied");check(calls==1,"callback count");});
    MessageAdmissionQueue queue(f.tree,f.routes);
    auto drain=[&]{unsigned calls=0; check(queue.try_dispatch([&](const auto& meta,const auto& actual){++calls;check(meta.sender.domain==f.sender && meta.sender.worker==f.worker && meta.target==f.target && !meta.broker,"identity mismatch");verify(actual);})==QueueDispatchResult::delivered,"queue dispatch failed");check(calls==1,"queue callback count");};
    measure("policy_fifo",size,rep,[&]{check(queue.enqueue(f.sender,f.worker,f.target,msg),"enqueue denied");drain();});
    {
        ProcessWorker process(spec(child,"echo"));check(static_cast<bool>(process.start()),"process start failed");
        measure("process_ipc",size,rep,[&]{auto r=process.request(request);check(r.status && r.id && r.payload==request,"IPC reply mismatch");});
        check(static_cast<bool>(process.shutdown()),"process shutdown failed");
    }
    {
        ProcessWorker process(spec(child,"message-identity-a"));check(static_cast<bool>(process.start()),"routed process start failed");
        ProcessMessageAdmission adapter(f.tree,process,f.identity,1,f.routes);
        measure("process_policy_fifo",size,rep,[&]{check(adapter.request_and_enqueue(f.target,msg.topic,request,queue),"process routing failed");drain();});
        check(static_cast<bool>(process.shutdown()),"routed process shutdown failed");
    }
    {
        ProcessPool pool({spec(child,"message-identity-a")});check(static_cast<bool>(pool.start()),"pool start failed");
        ProcessPoolMessageAdmission adapter(f.tree,pool,0,f.identity,1,f.routes);
        measure("pool_policy_fifo",size,rep,[&]{check(adapter.request_and_enqueue(f.target,msg.topic,request,queue),"pool routing failed");drain();});
        check(static_cast<bool>(pool.shutdown()),"pool shutdown failed");
    }
    {
        TlsPair pair(certs); TlsSessionSource source(std::move(pair.server),f.identity,1,f.target);
        MultinodeMessageAdmission adapter(f.tree,source,source.identity(),f.identity,f.routes);
        std::uint64_t seq=0;
        measure("tls_policy_fifo",size,rep,[&]{check(pair.client->send(++seq,1,msg),"TLS send failed");check(adapter.try_enqueue(f.target,queue),"TLS routing failed");drain();});
    }
    check(queue.try_dispatch([](const auto&,const auto&){})==QueueDispatchResult::empty,"unexpected queued message");
}
}
int main(int argc,char** argv) {
    try {
        check(argc==3,"usage: workers_baseline <child> <test TLS fixtures>");
        Workers::Worker::ThreadPool threads;
        std::cout << "meta\tworkers\t" << threads.worker_count() << '\n';
        std::cout << "meta\topenssl\t" << OpenSSL_version(OPENSSL_VERSION) << '\n';
        for(unsigned rep=1;rep<=repetitions;++rep) {
            for(unsigned size:{64u,4096u}) run(size,rep,argv[1],argv[2],threads);
            measure("mtls_connect",0,rep,[&]{TlsPair pair(argv[2]);},2,10);
        }
        threads.close();
        return 0;
    } catch(const std::exception& e){std::cerr << "Baseline failed: " << e.what() << '\n';return 1;}
}
