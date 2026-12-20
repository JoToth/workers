#include <Workers/worker/thread_pool.hpp>
#include <atomic>
#include <future>
#include <latch>
#include <iostream>
#include <cstdlib>
#include <stdexcept>
using namespace Workers::Worker;
using namespace std::chrono_literals;
#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " << #x << '\n'; std::abort(); } } while(false)
int main() {
    ThreadPool pool({.thread_count=2, .max_outstanding=2});
    CHECK(pool.worker_count()==2);
    ThreadPool other({.thread_count=1});
    auto foreign=other.try_get_worker(0).value();
    CHECK(!pool.submit_to(foreign, []{}));
    CHECK(!pool.push({.worker=foreign}, []{}));
    CHECK(!pool.try_get_worker(2));
    std::latch entered(2), release(1);
    auto task=[&]{ entered.count_down(); release.wait(); };
    CHECK(pool.push(task)); CHECK(pool.push(task)); entered.wait();
    CHECK(!pool.push([]{}));
    release.count_down(); CHECK(pool.drain()); CHECK(!pool.push([]{}));
    CHECK(pool.drain());

    ThreadPool strict({.thread_count=2});
    std::promise<std::size_t> p; auto future=p.get_future();
    auto handle=strict.try_get_worker(1).value();
    std::latch blocking(1), unblock(1);
    CHECK(strict.submit_to(handle,[&]{blocking.count_down();unblock.wait();}));
    blocking.wait();
    CHECK(strict.push({.worker=handle}, [q=std::move(p)]() mutable {q.set_value(current_worker_id().value());}));
    std::promise<void> other_lane; auto other_done=other_lane.get_future();
    CHECK(strict.submit_to(strict.try_get_worker(0).value(),[&]{other_lane.set_value();}));
    CHECK(other_done.wait_for(2s)==std::future_status::ready);
    unblock.count_down(); CHECK(strict.drain()); CHECK(future.get()==1);

    // A preferred (not strict) task can be stolen while its lane is blocked.
    ThreadPool stealing({.thread_count=2});
    auto lane0=stealing.try_get_worker(0).value(), lane1=stealing.try_get_worker(1).value();
    std::latch blocked0(1), free0(1);
    CHECK(stealing.submit_to(lane0,[&]{blocked0.count_down();free0.wait();}));
    blocked0.wait();
    std::promise<std::size_t> stolen; auto stolen_result=stolen.get_future();
    CHECK(stealing.push({.worker=lane0,.strict=false},[&]{stolen.set_value(current_worker_id().value());}));
    CHECK(stealing.submit_to(lane1,[]{}));
    CHECK(stolen_result.wait_for(2s)==std::future_status::ready);
    CHECK(stolen_result.get()==1); free0.count_down(); CHECK(stealing.drain());

    std::atomic<int> errors{};
    ThreadPool resilient({.thread_count=1,.max_outstanding=1,.on_task_error=[&](std::exception_ptr e){
        try { std::rethrow_exception(e); } catch (const std::runtime_error&) { ++errors; }
        throw std::runtime_error("observer");
    }});
    CHECK(resilient.submit([]{throw std::runtime_error("task");}));
    std::promise<void> done; auto completed=done.get_future();
    auto after=[&]{CHECK(!resilient.drain());done.set_value();};
    auto limit=std::chrono::steady_clock::now()+2s;
    while (!resilient.push(after)) {
        CHECK(std::chrono::steady_clock::now()<limit);
        std::this_thread::yield();
    }
    CHECK(completed.wait_for(2s)==std::future_status::ready);
    CHECK(resilient.drain()); CHECK(errors==1);
    ThreadPool no_observer({.thread_count=1});
    CHECK(no_observer.push([]{throw 1;})); CHECK(no_observer.drain());
    ThreadPool stopped({.thread_count=1}); stopped.request_stop(); stopped.request_stop();
    CHECK(!stopped.submit([]{}));
    ThreadPool pinned({.pin_threads=true,.thread_count=1}); CHECK(pinned.drain());
    // Even reuse of the same pool storage cannot authenticate an old handle.
    std::optional<ThreadPool> recycled; recycled.emplace(ThreadPoolOptions{.thread_count=1});
    auto stale=recycled->try_get_worker(0).value(); recycled.reset();
    recycled.emplace(ThreadPoolOptions{.thread_count=1}); CHECK(!recycled->submit_to(stale,[]{}));
    CHECK(recycled->drain());
}
