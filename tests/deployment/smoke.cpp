// Installed-library acceptance example, not a network daemon or a sandbox SDK.
#include <Workers/runtime/linux_isolation.hpp>
#include <Workers/runtime/tls_authenticated_channel.hpp>
#include <Workers/process/process_worker.hpp>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>

namespace {
using namespace Workers::runtime;
using namespace Workers::process;
using Workers::Queue::Message;
using namespace std::chrono_literals;
namespace fs=std::filesystem;
void check(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
void passed(const char* stage) { std::cout << "PASS " << stage << std::endl; }
std::string line(const fs::path& path) {
    std::ifstream input(path); std::string result;
    check(static_cast<bool>(std::getline(input,result)),"kernel observation unreadable"); return result;
}
std::string membership(pid_t pid) {
    std::ifstream input("/proc/"+std::to_string(pid)+"/cgroup"); std::string s;
    while (std::getline(input,s)) if (s.starts_with("0::/")) return s.substr(3);
    throw std::runtime_error("unified cgroup membership missing");
}
struct Fd {
    int fd;
    explicit Fd(int value):fd(value){check(fd>=0,"TCP socket creation failed");}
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
        check(::bind(listener.fd,reinterpret_cast<sockaddr*>(&addr),sizeof(addr))==0,"loopback bind failed");
        check(::listen(listener.fd,1)==0,"listen failed");
        socklen_t len=sizeof(addr);
        check(::getsockname(listener.fd,reinterpret_cast<sockaddr*>(&addr),&len)==0,"getsockname failed");
        check(::connect(client.fd,reinterpret_cast<sockaddr*>(&addr),sizeof(addr))==0,"connect failed");
        return ::accept4(listener.fd,nullptr,nullptr,SOCK_CLOEXEC);
    }
};
void verify_file(const fs::path& path,bool key) {
    struct stat s{};
    check(::lstat(path.c_str(),&s)==0 && S_ISREG(s.st_mode),"credential missing or not a regular file");
    if (key) check(s.st_uid==::geteuid() && !(s.st_mode & 0077),"private key owner or permissions unsafe");
}
TlsChannelOptions options(const fs::path& dir, bool client, bool wrong_peer, bool revoked) {
    const std::string role=client?(revoked?"revoked":"client"):"server";
    const auto ca=dir/"ca.pem", cert=dir/(role+".pem"), key=dir/(role+".key.pem"), crl=dir/"ca.crl.pem";
    verify_file(ca,false); verify_file(cert,false); verify_file(key,true); verify_file(crl,false);
    return {ca.string(),cert.string(),key.string(),
        client?(wrong_peer?"unexpected.example.test":"server.example.test"):"client.example.test",crl.string(),2s,2s};
}
void transport(const fs::path& dir,const fs::path& child,bool wrong_peer,bool revoked) {
    // Validate local credential material before any connection or child startup.
    const auto client_opts=options(dir,true,wrong_peer,revoked), server_opts=options(dir,false,false,false);
    {
        TcpPair pair;
        auto accept=std::async(std::launch::async,[&]{return TlsAuthenticatedChannel::authenticate(pair.server.fd,TlsChannelRole::server,server_opts);});
        auto client=TlsAuthenticatedChannel::authenticate(pair.client.fd,TlsChannelRole::client,client_opts);
        auto server=accept.get();
        check(client && server,"mTLS authentication refused");
        check(client->identity().peer=="server.example.test" && server->identity().peer=="client.example.test","authenticated principal mismatch");
        DomainTree tree;
        const auto sender=tree.create_child(tree.root()).value(), target=tree.create_child(tree.root()).value();
        const auto worker=tree.attach_worker(sender).value();
        const MessageIdentity identity{sender,worker};
        const std::vector<MessageRoute> routes{{sender,target}};
        MessageQueueLimits limits; limits.max_pending=2; limits.max_pending_per_route=2; limits.max_message_bytes=64; limits.max_pending_bytes=128;
        MessageAdmissionQueue queue(tree,routes,limits);
        TlsSessionSource source(std::move(server),identity,1,target);
        MultinodeMessageAdmission adapter(tree,source,source.identity(),identity,routes);
        const Message message{"smoke",{0,1,255,42}};
        check(client->send(1,1,message) && adapter.try_enqueue(target,queue),"TLS forwarding failed");
        unsigned delivered=0;
        check(queue.try_dispatch([&](const auto& meta,const auto& actual){
            check(meta.sender.domain==sender && meta.sender.worker==worker && meta.target==target && !meta.broker,"routing identity mismatch");
            check(actual.topic==message.topic && actual.body==message.body,"routing payload mismatch"); ++delivered;
        })==QueueDispatchResult::delivered && delivered==1,"FIFO dispatch failed");
        check(client->send(1,1,message) && !adapter.try_enqueue(target,queue),"replay was admitted");
        check(queue.try_dispatch([](const auto&,const auto&){})==QueueDispatchResult::empty,"unexpected queued data");
    }
    passed("mTLS CRL identity FIFO replay and teardown");
    {
        ProcessSpec spec; spec.legacy_request_reply=true; spec.executable=child; spec.arguments={"echo"}; spec.environment={"PATH=/usr/bin:/bin"};
        spec.startup_timeout=2s; spec.request_timeout=2s; spec.shutdown_timeout=1s; spec.max_frame_size=4096;
        ProcessWorker process(spec); check(static_cast<bool>(process.start()),"process startup failed");
        const ByteBuffer request{std::byte{0},std::byte{255},std::byte{42}};
        const auto result=process.request(request);
        check(result.status && result.id && result.payload==request,"process reply mismatch");
        check(static_cast<bool>(process.shutdown()),"process shutdown failed");
    }
    passed("process startup IPC shutdown");
}
void kernel(const fs::path& probe) {
    check(::geteuid()!=0,"delegated nonroot service required");
    const char* root=std::getenv("WORKERS_TEST_DELEGATED_CGROUP_ROOT");
    check(root && *root,"explicit delegated cgroup root required");
    Supervisor supervisor; LinuxIsolation isolation(supervisor);
    check(isolation.set_delegated_cgroup_root(root),"delegated cgroup root rejected");
    auto domain=supervisor.create_domain(supervisor.root(),CapabilitySet::of({Capability::create_domain}));
    check(domain && supervisor.start_domain(*domain),"kernel domain startup failed");
    IsolationPolicy policy; policy.restrict_memory_bytes(64ULL*1024*1024); policy.restrict_process_count(3);
    policy.deny_network_egress(); policy.deny_syscall(SYS_getppid,EPERM);
    check(isolation.set_policy(*domain,policy),"kernel policy registration failed");
    const auto weaker=isolation.launch(*domain,{},probe.string(),{"hold"});
    check(weaker.status==LaunchStatus::denied && !weaker.child_pid && !isolation.has_kernel_attestation(*domain),"mandatory policy downgrade accepted");
    const auto host=membership(::getpid()); const auto net=fs::read_symlink("/proc/self/ns/net").string();
    const auto child=isolation.launch(*domain,policy,probe.string(),{"combined-security",net,host});
    if (child.status!=LaunchStatus::enforced) std::cerr << "kernel setup errno: " << LinuxIsolation::last_kernel_setup_errno() << '\n';
    check(child.status==LaunchStatus::enforced && child.child_pid,"mandatory kernel launch failed");
    bool observed=false;
    for (int i=0;i<250;++i) {
        siginfo_t info{};
        check(::waitid(P_PID,static_cast<id_t>(*child.child_pid),&info,WEXITED|WNOWAIT|WNOHANG)==0,"kernel probe wait failed");
        if(info.si_pid){observed=info.si_code==CLD_EXITED && info.si_status==0;break;}
        std::this_thread::sleep_for(10ms);
    }
    check(observed,"independent kernel probe failed");
    check(isolation.stop(*domain),"kernel probe cleanup failed");
    const auto held=isolation.launch(*domain,policy,probe.string(),{"hold"});
    check(held.status==LaunchStatus::enforced && held.child_pid && isolation.has_kernel_attestation(*domain),"live kernel launch failed");
    const auto member=membership(*held.child_pid);
    const auto leaf=fs::canonical(fs::path("/sys/fs/cgroup")/fs::path(member).relative_path());
    const auto delegated=fs::canonical(root);
    const auto rel=leaf.lexically_relative(delegated);
    check(member!=host && !rel.empty() && rel!="." && *rel.begin()!="..","unexpected kernel cgroup membership");
    check(line(leaf/"memory.max")=="67108864" && line(leaf/"pids.max")=="3","kernel limits mismatch");
    check(isolation.stop(*domain) && supervisor.stop_domain(*domain),"physical/logical shutdown failed");
    check(!fs::exists(leaf) && !isolation.has_kernel_attestation(*domain),"kernel teardown incomplete");
    passed("mandatory namespace seccomp cgroup policy limits teardown");
}
}
int main(int argc,char** argv) {
    try {
        check(argc==5,"usage: workers_deployment_smoke --full|--transport|--wrong-peer|--revoked CREDENTIALS ECHO PROBE");
        const std::string mode=argv[1];
        check(mode=="--full" || mode=="--transport" || mode=="--wrong-peer" || mode=="--revoked","unknown smoke mode");
        if(mode=="--full") kernel(argv[4]);
        transport(argv[2],argv[3],mode=="--wrong-peer",mode=="--revoked");
        std::cout << (mode=="--full"?"FULL DEPLOYMENT SMOKE PASSED":"TRANSPORT SMOKE PASSED") << std::endl;
        return 0;
    } catch(const std::exception& e){std::cerr << "DEPLOYMENT FAILED: " << e.what() << '\n'; return 1;}
}
