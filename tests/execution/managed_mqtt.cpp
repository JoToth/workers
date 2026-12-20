#include <dlfcn.h>
#include <Workers/Workers.hpp>
#include <Workers/multinode/connectors.hpp>
#include "../../src/runtime/cpuset.hpp"
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string_view>
#include <sched.h>
#include <thread>
#include <unistd.h>
using namespace Workers;
using namespace Workers::Multinode;
using namespace std::chrono_literals;
#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " << #x << '\n'; std::abort(); } } while(false)
namespace { thread_local bool fail_managed_stop=false; }
// Interpose the dependency, not the MQTT connector. The first stop is rejected;
// the second uses the actual WorkerHandle lifecycle implementation.
Workers::Status Workers::WorkerHandle::stop() const {
    using Fn=Workers::Status(*)(const Workers::WorkerHandle*);
    static auto real=reinterpret_cast<Fn>(dlsym(RTLD_NEXT,"_ZNK7Workers12WorkerHandle4stopEv"));
    if (!real) std::abort();
    if (fail_managed_stop) { fail_managed_stop=false; return {ErrorCode::cleanup_pending,execution::Phase::cleanup}; }
    return real(this);
}
static bool wait_for(const auto& predicate, std::chrono::seconds timeout=8s) {
    auto deadline=std::chrono::steady_clock::now()+timeout;
    while (!predicate() && std::chrono::steady_clock::now()<deadline) std::this_thread::sleep_for(20ms);
    return predicate();
}
int main(int argc, char** argv) {
    CHECK(argc==4 || argc==5);
    std::string uri=argv[1], mode=argv[2];
    const std::filesystem::path control=argv[3];
    MqttSecurityOptions security;
    if (mode=="tls" || mode=="bad-host" || mode=="bad-auth") {
        CHECK(argc==5); security={.username="workers-test",.password="workers-test-password",.ca_file=argv[4]};
    }
    if (mode=="bad-auth") security.password="incorrect";
    cpu_set_t allowed; CHECK(sched_getaffinity(0,sizeof(allowed),&allowed)==0);
    std::size_t cpu=0; while(cpu<CPU_SETSIZE && !CPU_ISSET(cpu,&allowed)) ++cpu; CHECK(cpu<CPU_SETSIZE);
    CgroupHandle group;
    if (const char* parent=std::getenv("WORKERS_TEST_MQTT_THREADED_PARENT")) {
        std::ifstream cpus(std::filesystem::path(parent)/"cpuset.cpus.effective"); std::string list;
        CHECK(std::getline(cpus,list));
        auto available=Workers::runtime::detail::parse_cpu_list(list); CHECK(available);
        auto candidate=std::find_if(available->begin(),available->end(),[&](auto n){return n<CPU_SETSIZE && CPU_ISSET(n,&allowed);});
        CHECK(candidate!=available->end()); cpu=*candidate;
        group=create_cgroup({.delegated_path=parent,.name="workers_mqtt_"+std::to_string(getpid()),.mode=CgroupMode::threaded,.cpus={cpu}});
        CHECK(group);
    }
    auto pool=create_pool({.lanes=1,.affinity={cpu},.cgroup=group}); CHECK(pool);
    auto invalid_thread=make_mqtt({.id="invalid",.broker_uri=uri},security,ThreadOptions{.affinity={CPU_SETSIZE}});
    CHECK(invalid_thread);
    bool rejected=false;
    try { invalid_thread->start({}); } catch(const std::runtime_error&) { rejected=true; }
    CHECK(rejected); invalid_thread->stop();
    auto prefix="workers/u09/"+std::to_string(getpid());
    for(int qos=0;qos<=2;++qos) {
        const auto topic=prefix+"/"+std::to_string(qos);
        MqttOptions opt{.id="receiver",.broker_uri=uri,.client_id="workers-rx-"+std::to_string(getpid()),.subscribe_topics={topic},.qos=qos};
        auto receiver=make_mqtt(opt,security,ThreadOptions{.affinity={cpu},.strict_affinity=true},pool); CHECK(receiver);
        auto sender=make_mqtt({.id="sender",.broker_uri=uri,.client_id="workers-tx-"+std::to_string(getpid()),.qos=qos},security,ThreadOptions{.affinity={cpu},.cgroup=group}); CHECK(sender);
        std::atomic<int> binary{},empty{},reconnected{};
        receiver->start([&](const Queue::Message& msg) {
            cpu_set_t actual; CHECK(sched_getaffinity(0,sizeof(actual),&actual)==0); CHECK(CPU_COUNT(&actual)==1 && CPU_ISSET(cpu,&actual));
            if(group) { std::ifstream in("/proc/thread-self/cgroup"); std::string line; CHECK(std::getline(in,line)); CHECK(line.ends_with("workers_mqtt_"+std::to_string(getpid()))); }
            CHECK(msg.topic==topic);
            if(msg.body.empty()) ++empty;
            else if (msg.body==std::vector<std::uint8_t>({0,2,255,0})) ++reconnected;
            else { CHECK(msg.body==std::vector<std::uint8_t>({0,1,255,0})); ++binary; }
        });
        sender->start({}); CHECK(pool.owned_threads().value()==2);
        if(mode=="bad-host" || mode=="bad-auth") {
            CHECK(wait_for([&]{try { sender->publish({topic,{0,1,255,0}}); } catch(const std::runtime_error& error) { return std::string_view(error.what())=="MQTT session stopped"; } return false;}));
            CHECK(binary==0); sender->stop(); receiver->stop(); break;
        }
        if (mode=="plain" && qos==0) {
            auto topic=prefix+"/queue-limit";
            auto blocked=make_mqtt({.id="queue-limit",.broker_uri=uri,.subscribe_topics={topic}},security,ThreadOptions{}); CHECK(blocked);
            std::atomic<bool> entered=false, release=false;
            blocked->start([&](const Queue::Message&) { entered=true; while(!release) std::this_thread::sleep_for(1ms); });
            CHECK(wait_for([&]{ if(entered) return true; sender->publish({topic,{}}); std::this_thread::sleep_for(50ms); return false; }));
            bool full=false;
            for(int i=0;i<257;++i) { try { blocked->publish({topic,{}}); } catch(const std::runtime_error& e) { full=std::string_view(e.what())=="MQTT outbound queue full"; break; } }
            release=true; blocked->stop(); CHECK(full);
        }
        bool oversized=false;
        try { sender->publish({topic,std::vector<std::uint8_t>(16*1024*1024)}); }
        catch(const std::length_error&) { oversized=true; }
        CHECK(oversized);
        auto deliver=[&](bool after_restart=false) {
            auto& count=after_restart?reconnected:binary;
            const int previous=count.load();
            auto deadline=std::chrono::steady_clock::now()+10s;
            while(count==previous && std::chrono::steady_clock::now()<deadline) {
                sender->publish({topic,{0,static_cast<std::uint8_t>(after_restart?2:1),255,0}}); std::this_thread::sleep_for(150ms);
            }
            CHECK(count>previous);
        };
        deliver(); sender->publish({topic,{}}); CHECK(wait_for([&]{return empty>0;}));
        if(mode=="plain" && qos==1) {
            // Harness restarts the same broker while both clients are alive.
            std::ofstream(control/"restart") << "restart\n";
            CHECK(wait_for([&]{return std::filesystem::exists(control/"restarted");},15s));
            deliver(true);
        }
        bool invalid=false; try { sender->publish({topic+"/#",{}}); } catch(const std::invalid_argument&) { invalid=true; } CHECK(invalid);
        if(mode=="plain" && qos==0) {
            fail_managed_stop=true; bool pending=false;
            try { receiver->stop(); } catch(const std::runtime_error& e) {
                pending=std::string_view(e.what())=="MQTT managed network thread cleanup pending";
            }
            CHECK(pending && !fail_managed_stop);
        }
        CHECK(pool.stop()); receiver->stop(); CHECK(pool.owned_threads().value()==1); sender->stop();
        CHECK(pool.start());
    }
    CHECK(pool.remove()); CHECK(Workers::stop()); if(group) CHECK(group.remove());
    std::cout << "MQTT " << mode << " PASS\n";
}
