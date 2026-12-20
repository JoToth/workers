#include <Workers/Workers.hpp>
#include <Workers/multinode/connectors.hpp>
#include <atomic>
#include <algorithm>
#include "../../src/runtime/cpuset.hpp"
#include <cstdlib>
#include <iostream>
#include <fstream>
#include <filesystem>
#include <chrono>
#include <thread>
#if WORKERS_ENABLE_MULTINODE && WORKERS_ENABLE_TCP
#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>
#endif
using namespace Workers;
using namespace Workers::runtime::detail;
#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " << #x << '\n'; std::abort(); } } while(false)
struct Warnings : syerror::TypedErrorHandlerDelegate<AffinityDiagnostic> {
    std::vector<AffinityWarning> seen;
    void callback(AffinityDiagnostic& d) override { seen.push_back(d.details); }
};
#if WORKERS_ENABLE_PROCESS_RUNTIME
static int kernel(bool threaded, bool body_only, const char* executable) {
    const char* root=std::getenv(threaded?"WORKERS_TEST_THREADED_CPUSET_PARENT":"WORKERS_TEST_CPUSET_PARENT");
    if (!root) { std::cout << "UNQUALIFIED: requires a writable delegated parent with cpuset enabled.\n"; return 77; }
    std::ifstream input(std::filesystem::path(root)/"cpuset.cpus.effective"); std::string text; CHECK(std::getline(input,text));
    auto allowed=parse_cpu_list(text); CHECK(allowed && !allowed->empty());
    const auto cpu=allowed->front(); std::size_t excluded=0;
    while (excluded<CPU_SETSIZE && std::binary_search(allowed->begin(),allowed->end(),excluded)) ++excluded;
    CHECK(excluded<CPU_SETSIZE);
    auto handler=std::make_shared<Warnings>(); auto delegates=std::make_shared<syerror::DelegateList>(); CHECK(delegates->add(handler));
    const auto mode=threaded?CgroupMode::threaded:CgroupMode::domain;
    const auto name="workers_cpuset_"+std::to_string(::getpid());
    CgroupCreateOptions top{.delegated_path=root,.name=name,.allow_children=true,.mode=mode,.cpus={cpu,excluded},.error_handlers=delegates};
    auto strict=top; strict.strict_affinity=true; CHECK(!create_cgroup(strict));
    auto empty=top; empty.cpus={excluded}; CHECK(!create_cgroup(empty));
    auto parent=create_cgroup(top); CHECK(parent); CHECK(parent.effective_affinity().value()==CpuList{cpu}); auto requested=top.cpus; std::sort(requested.begin(),requested.end()); CHECK(parent.requested_affinity().value()==requested); CHECK(handler->seen.size()==1);
    CHECK(handler->seen[0].excluded==CpuList{excluded}); CHECK(!handler->seen[0].cgroup_path.empty());
    auto leaf=create_cgroup({.parent=parent,.name="leaf",.mode=mode,.cpus={cpu,excluded}}); CHECK(leaf);
    CHECK(leaf.affinity_report()->warnings.size()==1); CHECK(leaf.effective_affinity().value()==CpuList{cpu});
    auto body=[cpu] { cpu_set_t actual; CHECK(sched_getaffinity(0,sizeof(actual),&actual)==0); CHECK(CPU_COUNT(&actual)==1 && CPU_ISSET(cpu,&actual)); };
    if (threaded) {
        auto thread=create_thread({.affinity={cpu,excluded},.cgroup=leaf},body); CHECK(thread);
        CHECK(thread.effective_affinity().value()==CpuList{cpu}); CHECK(thread.affinity_report()->warnings.size()==1);
        CHECK(thread.stop()); CHECK(thread.body_result().value() && bool(*thread.body_result().value())); CHECK(thread.remove());
#if WORKERS_ENABLE_MULTINODE
        auto pool=create_pool({.lanes=1,.affinity={cpu},.cgroup=leaf}); CHECK(pool);
        auto link=Multinode::make_inproc_link();
        auto receiver=Multinode::make_inproc(link,{.id="receiver",.endpoint=1},ThreadOptions{.affinity={cpu}},pool);
        auto sender=Multinode::make_inproc(link,{.id="sender",.endpoint=0}); CHECK(receiver && sender);
        std::atomic<bool> delivered=false;
        receiver->start([&](const Queue::Message&) {
            body(); std::ifstream membership("/proc/thread-self/cgroup"); std::string line;
            CHECK(std::getline(membership,line)); CHECK(line.ends_with(name+"/leaf")); delivered=true;
        });
        sender->publish({.topic="cpuset"});
        const auto limit=std::chrono::steady_clock::now()+std::chrono::seconds(3);
        while (!delivered && std::chrono::steady_clock::now()<limit) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        CHECK(delivered);
#if WORKERS_ENABLE_TCP
        int probe=::socket(AF_INET,SOCK_STREAM|SOCK_CLOEXEC,0); CHECK(probe>=0);
        sockaddr_in addr{}; addr.sin_family=AF_INET; addr.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
        CHECK(::bind(probe,reinterpret_cast<sockaddr*>(&addr),sizeof(addr))==0);
        socklen_t len=sizeof(addr); CHECK(::getsockname(probe,reinterpret_cast<sockaddr*>(&addr),&len)==0);
        CHECK(::close(probe)==0);
        auto tcp=Multinode::make_tcp({.id="tcp",.listen_port=ntohs(addr.sin_port)},ThreadOptions{.affinity={cpu}},pool); CHECK(tcp);
        delivered=false;
        tcp->start([&](const Queue::Message&) {
            body(); std::ifstream membership("/proc/thread-self/cgroup"); std::string line;
            CHECK(std::getline(membership,line)); CHECK(line.ends_with(name+"/leaf")); delivered=true;
        });
        int peer=-1;
        const auto tcp_limit=std::chrono::steady_clock::now()+std::chrono::seconds(3);
        while(peer<0 && std::chrono::steady_clock::now()<tcp_limit) {
            int fd=::socket(AF_INET,SOCK_STREAM|SOCK_CLOEXEC,0); CHECK(fd>=0);
            if(::connect(fd,reinterpret_cast<sockaddr*>(&addr),sizeof(addr))==0) peer=fd;
            else {::close(fd); std::this_thread::sleep_for(std::chrono::milliseconds(2));}
        }
        CHECK(peer>=0); std::uint32_t empty_frame[2]{};
        CHECK(::send(peer,empty_frame,sizeof(empty_frame),MSG_NOSIGNAL)==sizeof(empty_frame));
        while(!delivered && std::chrono::steady_clock::now()<tcp_limit) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        CHECK(delivered); CHECK(pool.owned_threads().value()==3); CHECK(pool.stop()); tcp->stop(); CHECK(::close(peer)==0);
#else
        CHECK(pool.stop());
#endif
        receiver->stop(); sender->stop(); CHECK(pool.remove());
#endif
    } else if (body_only) {
        auto worker=create_worker({.placement=Placement::child,.affinity={cpu,excluded},.cgroup=leaf},body); CHECK(worker);
        CHECK(worker.effective_affinity().value()==CpuList{cpu}); CHECK(worker.affinity_report()->warnings.size()==1);
        const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(3);
        while (!worker.body_result().value() && std::chrono::steady_clock::now()<until) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        CHECK(worker.body_result().value() && bool(*worker.body_result().value())); CHECK(worker.stop()); CHECK(worker.remove());
    }
    if (!threaded && !body_only) {
        execution::Runtime rt;
        auto child=rt.create_worker({rt.root(),{.placement=Placement::child,.executable=std::filesystem::absolute(executable).string(),
            .affinity={cpu,excluded},.arguments={"probe",std::to_string(cpu),name+"/leaf"},.cgroup=leaf},{}});
        CHECK(child); CHECK(rt.start(*child)); CHECK(rt.affinity_report(*child)->members==std::vector<CpuList>{{cpu}});
        const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(3);
        while (!rt.process_exit(*child).value() && std::chrono::steady_clock::now()<until) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        CHECK(rt.process_exit(*child).value() && rt.process_exit(*child).value()->exit_code==0);
        CHECK(rt.stop(*child)); CHECK(rt.remove(*child)); CHECK(rt.close());
    }
    CHECK(leaf.remove()); CHECK(parent.remove()); CHECK(stop());
    CHECK(!std::filesystem::exists(std::filesystem::path(root)/name)); return 0;
}
#endif
int main(int argc,char** argv) {
#if WORKERS_ENABLE_PROCESS_RUNTIME
    if (argc==4 && std::string_view(argv[1])=="probe") {
        cpu_set_t mask; CHECK(sched_getaffinity(0,sizeof(mask),&mask)==0);
        CHECK(CPU_COUNT(&mask)==1 && CPU_ISSET(std::stoul(argv[2]),&mask));
        std::ifstream membership("/proc/self/cgroup"); std::string line; CHECK(std::getline(membership,line)); CHECK(line.ends_with(argv[3])); return 0;
    }
    if (argc>1) {
        CHECK(argc==2);
        const std::string_view mode=argv[1];
        CHECK(mode=="threaded" || mode=="domain" || mode=="domain-body");
        return kernel(mode=="threaded",mode=="domain-body",argv[0]);
    }
#else
    (void)argc; (void)argv;
#endif
    CHECK(parse_cpu_list("0-2,4,7-8\n")==std::optional<CpuList>({0,1,2,4,7,8}));
    CHECK(parse_cpu_list("\n")->empty());
    for (auto text : {"1,", "1,,2", "2-1", "1-3,2", "-1", "1-", "1 x", "1024", "1\n2", "1-2-3"}) CHECK(!parse_cpu_list(text));
    CHECK(format_cpu_list({0,2,4})=="0,2,4");
    CHECK(intersect_cpu_lists({5,1,3},{1,2,3})==CpuList({1,3}));
    CHECK(intersect_cpu_lists({5},{1,2,3}).empty());
    CHECK(!create_cgroup({.delegated_path="/tmp",.name="invalid",.cpus={1,1}}));
    CHECK(!open_cgroup({.path="/tmp",.cpus={CPU_SETSIZE}}));
}
