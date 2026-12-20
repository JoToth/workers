#include <Workers/Workers.hpp>
#include <chrono>
#include <latch>
#include <stop_token>
int main() {
    auto worker = Workers::create_worker({.thread_type=Workers::ThreadType::dedicated});
    if (!worker) return 1;
    auto task=worker.push([]{return 42;});
    if (!task || !task.wait_until(std::chrono::steady_clock::now()+std::chrono::seconds(5))) return 2;
    auto result=task.take_result();
    if (!result || *result!=42) return 3;
    std::latch entered(1), released(1);
    auto cancelled=worker.push([&](std::stop_token token){
        entered.count_down(); released.wait(); return token.stop_requested();
    });
    if (!cancelled) return 4;
    entered.wait();
    auto status=cancelled.cancel();
    auto outcome=cancelled.take_result();
    released.count_down();
    if (!status || outcome.status().code!=Workers::ErrorCode::cancelled) return 5;
    if (!Workers::stop()) return 6;
    if (!Workers::start()) return 7;
    using namespace std::chrono_literals;
    std::latch timed_entered(1), timed_release(1);
    auto timed=Workers::push({.timeout={.thread={.task=200ms}},.timeout_action=Workers::TimeoutAction::request_stop}, [&](std::stop_token token){
        timed_entered.count_down(); timed_release.wait(); return token.stop_requested();
    });
    if (!timed) return 8;
    timed_entered.wait();
    bool expired=timed.wait_until(std::chrono::steady_clock::now()+3s);
    // The deadline outcome precedes the asynchronous stop signal; do not
    // infer token observation from readiness alone.
    auto timed_outcome=timed.take_result();
    timed_release.count_down();
    if (!expired || timed_outcome.status().code!=Workers::ErrorCode::deadline_exceeded) return 9;
    auto untimed=Workers::push({.timeout={.thread={.task=Workers::timeout::off}}}, []{return 23;});
    if (!untimed || !untimed.wait_until(std::chrono::steady_clock::now()+3s) || *untimed.take_result()!=23) return 10;
    auto routed=Workers::push({.priority=Workers::Priority::high,.routing_key=7}, []{return 17;});
    if (!routed || !routed.wait_until(std::chrono::steady_clock::now()+3s) || *routed.take_result()!=17) return 11;
    return Workers::stop()?0:12;
}
