#include <Workers/Workers.hpp>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <thread>
#if defined(__linux__)
#include <sched.h>
#endif
using namespace Workers;
using namespace std::chrono_literals;
#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " << #x << '\n'; std::abort(); } } while(false)
template<class T> concept HasPush = requires(T t) { t.push([]{}); };
static_assert(!HasPush<ThreadHandle> && HasPush<PoolHandle>);
static void await(const std::atomic<bool>& flag) {
    auto until=std::chrono::steady_clock::now()+3s;
    while (!flag && std::chrono::steady_clock::now()<until) std::this_thread::sleep_for(1ms);
    CHECK(flag);
}
int main() {
    std::atomic<bool> owned_entered{}, owned_stopped{}, handled_entered{}, handled_stopped{}, independent_entered{}, independent_stopped{};
    auto body=[](std::stop_token token, std::atomic<bool>& entered, std::atomic<bool>& stopped) {
        CHECK(!Worker::current_worker_id());
        entered=true;
        while (!token.stop_requested()) std::this_thread::sleep_for(1ms);
        stopped=true;
    };
    auto handled=create_thread({}, body, std::ref(handled_entered), std::ref(handled_stopped)); CHECK(handled);
    await(handled_entered); CHECK(!try_get_worker()); CHECK(!push([]{std::abort();}));
    auto pool=create_pool({.lanes=2}); CHECK(pool);
    auto owned=pool.create_thread({}, body, std::ref(owned_entered), std::ref(owned_stopped)); CHECK(owned); await(owned_entered);
    auto independent=create_thread({}, body, std::ref(independent_entered), std::ref(independent_stopped)); CHECK(independent); await(independent_entered);
    CHECK(pool.add(handled,{.stop_with_pool=true})); CHECK(pool.add(independent)); CHECK(!pool.add(owned));
    auto counts=pool.thread_counts(); CHECK(counts && counts->owned==3 && counts->handled==2);
    auto other=create_pool(); CHECK(other); CHECK(other.add(handled).code==ErrorCode::busy);
    CHECK(other.stop()); CHECK(other.remove());
    auto task=pool.push([]{ CHECK(Worker::current_worker_id()); return 42; }); CHECK(task && task.wait_until(std::chrono::steady_clock::now()+3s)); CHECK(*task.take_result()==42);
    CHECK(pool.stop()); CHECK(owned_stopped); await(handled_stopped); CHECK(!independent_stopped);
    CHECK(!owned.start()); CHECK(handled); CHECK(independent); CHECK(!pool.remove(owned));
    CHECK(pool.start()); owned_entered=false; owned_stopped=false; CHECK(owned.start()); await(owned_entered);
    CHECK(pool.remove(independent)); CHECK(pool.thread_counts()->handled==1);
    CHECK(pool.stop()); CHECK(owned_stopped); CHECK(pool.remove()); CHECK(!owned); CHECK(handled); CHECK(independent && !independent_stopped);
    CHECK(handled.stop()); CHECK(handled.remove()); CHECK(independent.stop()); CHECK(independent.remove());
    auto failing=create_thread({}, []{throw 1;}); CHECK(failing); CHECK(failing.stop()); CHECK(failing.body_result().value()->code==ErrorCode::task_failed); CHECK(failing.remove());
#if defined(__linux__)
    cpu_set_t cpus; CHECK(sched_getaffinity(0,sizeof(cpus),&cpus)==0);
    std::size_t cpu=0; while (cpu<CPU_SETSIZE && !CPU_ISSET(cpu,&cpus)) ++cpu; CHECK(cpu<CPU_SETSIZE);
    auto pinned=create_thread({.affinity={cpu}}, [cpu]{cpu_set_t actual; CHECK(sched_getaffinity(0,sizeof(actual),&actual)==0); CHECK(CPU_COUNT(&actual)==1 && CPU_ISSET(cpu,&actual));});
    CHECK(pinned); CHECK(pinned.stop()); CHECK(pinned.remove());
    CHECK(!create_thread({.affinity={CPU_SETSIZE}}, []{std::abort();}));
#endif
    CHECK(stop());
}
