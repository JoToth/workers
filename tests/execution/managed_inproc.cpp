#include <Workers/Workers.hpp>
#include <Workers/multinode/connectors.hpp>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <string_view>
#include <stdexcept>
#include <new>
#include <utility>
#include <iostream>
#include <sched.h>
#include <thread>
using namespace Workers;
using namespace Workers::Multinode;
using namespace std::chrono_literals;
#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " << #x << '\n'; std::abort(); } } while(false)
namespace { thread_local bool allocation_fault=false; }
void* operator new(std::size_t n) {
    if (std::exchange(allocation_fault,false)) throw std::bad_alloc();
    if (auto* p=std::malloc(n?n:1)) return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p,std::size_t) noexcept { std::free(p); }
int main() {
    auto fault_link=make_inproc_link(); InprocOptions fault_options{.id="fault",.endpoint=0};
    auto fault_pool=create_pool(); CHECK(fault_pool);
    allocation_fault=true; auto a=make_inproc(fault_link,fault_options); CHECK(!a && !allocation_fault);
    allocation_fault=true; auto b=make_inproc(fault_link,fault_options,ThreadOptions{}); CHECK(!b && !allocation_fault);
    allocation_fault=true; auto c=make_inproc(fault_link,fault_options,ThreadOptions{},fault_pool); CHECK(!c && !allocation_fault);
    CHECK(make_inproc(fault_link,fault_options)); CHECK(fault_pool.remove());

    cpu_set_t set; CHECK(sched_getaffinity(0,sizeof(set),&set)==0);
    std::size_t cpu=0; while(cpu<CPU_SETSIZE && !CPU_ISSET(cpu,&set)) ++cpu; CHECK(cpu<CPU_SETSIZE);
    auto pool=create_pool({.lanes=1}); CHECK(pool);
    auto link=make_inproc_link(); auto sender=make_inproc(link,{.id="sender",.endpoint=0});
    auto receiver=make_inproc(link,{.id="receiver",.endpoint=1},ThreadOptions{.affinity={cpu},.strict_affinity=true},pool);
    CHECK(sender && receiver); std::atomic<int> received{};
    receiver->start([&](const Queue::Message& msg){cpu_set_t actual; CHECK(sched_getaffinity(0,sizeof(actual),&actual)==0); CHECK(CPU_COUNT(&actual)==1 && CPU_ISSET(cpu,&actual)); CHECK(msg.topic=="work"); ++received;});
    CHECK(pool.owned_threads().value()==2); CHECK(pool.handled_threads().value()==0);
    sender->publish({.topic="work"}); auto deadline=std::chrono::steady_clock::now()+2s;
    while(received==0 && std::chrono::steady_clock::now()<deadline) std::this_thread::sleep_for(1ms);
    CHECK(received==1); CHECK(pool.stop()); receiver->stop(); CHECK(pool.owned_threads().value()==1); CHECK(pool.remove());
    sender->stop();
    { auto link=make_inproc_link(); auto tx=make_inproc(link,{.id="self-tx",.endpoint=0});
      auto rx=make_inproc(link,{.id="self-rx",.endpoint=1},ThreadOptions{}); CHECK(tx && rx);
      std::atomic<bool> rejected=false;
      rx->start([&](const Queue::Message&) { try { rx->stop(); } catch(const std::runtime_error& e) { rejected=std::string_view(e.what())=="inproc managed receive thread cleanup pending"; } });
      tx->publish({.topic="self"}); auto until=std::chrono::steady_clock::now()+2s;
      while(!rejected && std::chrono::steady_clock::now()<until) std::this_thread::sleep_for(1ms);
      CHECK(rejected); rx->stop(); tx->stop(); }
    auto link2=make_inproc_link(); auto standalone=make_inproc(link2,{.id="standalone",.endpoint=1},ThreadOptions{.affinity={cpu}}); CHECK(standalone);
    standalone->start([](const Queue::Message&){}); standalone->stop();
    auto invalid=make_inproc(make_inproc_link(),{.id="invalid",.endpoint=0},ThreadOptions{.affinity={CPU_SETSIZE}}); CHECK(invalid);
    bool threw=false; try { invalid->start([](const Queue::Message&){std::abort();}); } catch(const std::runtime_error&) { threw=true; } CHECK(threw);
    auto pool2=create_pool(); CHECK(pool2);
    auto receiver2=make_inproc(make_inproc_link(),{.id="removed-pool",.endpoint=0},ThreadOptions{},pool2); CHECK(receiver2);
    receiver2->start([](const Queue::Message&){}); CHECK(pool2.remove()); receiver2->stop();
    CHECK(stop());
}
