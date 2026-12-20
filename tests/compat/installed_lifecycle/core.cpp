#include <Workers/Workers.hpp>
#include "resource_snapshot.hpp"
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <dlfcn.h>
#include <iostream>
#include <string_view>

using namespace lifecycle;
using namespace Workers;
static_assert(WORKERS_ENABLE_PROCESS_RUNTIME==EXPECT_PROCESS && WORKERS_ENABLE_TLS==EXPECT_PROCESS && WORKERS_ENABLE_MQTT==0);
namespace {
void verify_library(const char* expected) {
    Dl_info info{}; std::error_code ec;
    require(dladdr(reinterpret_cast<const void*>(&Workers::start),&info) && info.dli_fname &&
            std::filesystem::equivalent(info.dli_fname,expected,ec) && !ec,"wrong installed shared library loaded");
}
// Do not let exceptions leave active service tasks referring to destroyed local state.
struct StopService { ~StopService() { (void)Workers::stop(); } };
template<class T> auto finish(Workers::Request<T>& task) {
    require(bool(task) && task.wait_until(std::chrono::steady_clock::now()+5s),"request rejected or timed out");
    return task.take_result();
}
void request(int n) { auto task=Workers::push([n]{return n;}); auto result=finish(task); require(result && *result==n,"wrong task result"); }
void explicit_service() {
    const auto before=resources(); StopService stop;
    auto options=WorkerOptions{}; options.lanes=2;
    require(bool(Workers::start(options)),"explicit start failed");
    auto first=try_get_worker(); require(bool(first),"default worker missing");
    for (int generation=0;generation<5;++generation) {
        if (generation) require(bool(Workers::start(options)),"restart failed");
        auto fresh=try_get_worker(); require(bool(fresh),"new generation missing");
        if (generation) require(first.status().code==ErrorCode::stale_handle,"old generation revived");
        require(Workers::start(options).code==ErrorCode::invalid_state,"duplicate start accepted");
        request(generation);
        auto self=fresh.push([] {return Workers::stop();}); auto status=finish(self);
        require(status && status->code==ErrorCode::would_deadlock,"self-stop not refused");
        require(bool(Workers::stop()) && bool(Workers::stop()),"stop not idempotent");
        require(fresh.status().code==ErrorCode::stale_handle,"stopped generation remains valid");
        require(!fresh.push([]{return 0;}) && !Workers::push([]{return 0;}),"stopped generation admitted task");
        restored(before);
    }
}
void lazy_service() {
    const auto before=resources(); StopService stop;
    require(try_get_worker().status().code==ErrorCode::worker_unavailable,"idle service unexpectedly ready");
    PushOptions invalid; invalid.lanes=0;
    require(!Workers::push(invalid,[]{return 0;}) && !try_get_worker(),"invalid first use initialized service");
    request(17);
    auto old=try_get_worker(); require(bool(old),"lazy initialization failed");
    require(bool(Workers::stop()),"lazy service stop failed");
    require(!Workers::push([]{return 0;}),"post-stop implicit restart accepted");
    restored(before);
    auto invalid_options=WorkerOptions{}; invalid_options.lanes=0;
    require(!Workers::start(invalid_options),"invalid configuration accepted");
    require(!Workers::push([]{return 0;}),"failed initialization admitted task");
    require(bool(Workers::stop()),"failed initialization cleanup failed"); restored(before);
    require(bool(Workers::start()),"explicit recovery failed"); request(19);
    require(old.status().code==ErrorCode::stale_handle,"lazy generation revived");
    require(bool(Workers::stop()),"recovered service stop failed"); restored(before);
}
struct Flags { std::atomic<bool> entered{}, stopped{}; };
void await(const std::atomic<bool>& flag) {
    const auto limit=std::chrono::steady_clock::now()+5s;
    while (!flag.load() && std::chrono::steady_clock::now()<limit) std::this_thread::sleep_for(1ms);
    require(flag.load(),"managed thread did not reach expected state");
}
void pool_lifetime() {
    const auto before=resources(); Flags owned,handled,independent; StopService stop;
    auto body=[](std::stop_token token, Flags& f) {
        f.entered=true;
        while (!token.stop_requested()) std::this_thread::sleep_for(1ms);
        f.stopped=true;
    };
    auto options=WorkerOptions{}; options.lanes=2;
    auto pool=create_pool(options); require(bool(pool),"pool creation failed");
    auto a=pool.create_thread({},body,std::ref(owned)); require(bool(a),"owned thread creation failed"); await(owned.entered);
    auto b=create_thread({},body,std::ref(handled)); require(bool(b),"handled thread creation failed"); await(handled.entered);
    auto c=create_thread({},body,std::ref(independent)); require(bool(c),"independent thread creation failed"); await(independent.entered);
    require(bool(pool.add(b,{.stop_with_pool=true})) && bool(pool.add(c)),"pool association failed");
    auto counts=pool.thread_counts(); require(counts && counts->owned==3 && counts->handled==2,"wrong ownership inventory");
    auto task=pool.push([]{return 42;}); auto result=finish(task); require(result && *result==42,"pool task failed");
    require(bool(pool.stop()),"pool stop failed"); await(owned.stopped); await(handled.stopped);
    require(!independent.stopped && !a.start(),"pool ownership or stopped state violated");
    require(bool(pool.start()),"pool restart failed"); owned.entered=false; owned.stopped=false;
    require(bool(a.start()),"owned thread restart failed"); await(owned.entered);
    require(bool(pool.remove(c)),"independent detach failed");
    require(bool(pool.stop()),"restarted pool stop failed"); await(owned.stopped);
    require(bool(pool.remove()) && !a && b && c && !independent.stopped,"pool removal broke ownership");
    require(bool(b.stop()) && bool(b.remove()) && bool(c.stop()) && bool(c.remove()),"external thread cleanup failed");
    require(!b && !c && !pool,"removed handles remain valid");
    require(bool(Workers::stop()),"service close failed"); restored(before);
}
std::atomic<int> exit_count{};
Resources exit_baseline{};
void verify_exit() noexcept {
    try {
        require(exit_count.load()==8,"static service teardown did not drain all admitted tasks");
        restored(exit_baseline);
        std::puts("PASS: lifecycle_exit_drain"); std::fflush(stdout);
    } catch (const std::exception& e) { std::fprintf(stderr,"FAIL: %s\n",e.what()); std::fflush(stderr); std::_Exit(1); }
}
void exit_drain() {
    exit_baseline=resources();
    // Register before the lazy service's static destructor so the verifier runs after it.
    require(std::atexit(verify_exit)==0,"atexit registration failed");
    for (int i=0;i<8;++i) {
        auto task=Workers::push([]{std::this_thread::sleep_for(15ms); ++exit_count;});
        if (!task) std::_Exit(1);
    }
}
}
int main(int argc,char** argv) {
    try {
        require(argc==3,"expected test mode and installed library"); verify_library(argv[2]);
        const std::string_view mode=argv[1];
        if (mode=="lifecycle_explicit") explicit_service();
        else if (mode=="lifecycle_lazy") lazy_service();
        else if (mode=="lifecycle_pool") pool_lifetime();
        else if (mode=="lifecycle_exit_drain") {exit_drain(); return 0;}
        else throw std::runtime_error("unknown test mode");
        std::cout<<"PASS: "<<mode<<'\n'; return 0;
    } catch (const std::exception& e) {std::cerr<<"FAIL: "<<e.what()<<'\n'; return 1;}
}
