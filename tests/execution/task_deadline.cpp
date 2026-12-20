#include <Workers/Workers.hpp>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <latch>
#include <thread>
using namespace std::chrono_literals;
#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " << #x << '\n'; std::abort(); } } while (false)
int main() {
    using namespace Workers;
    using Clock = std::chrono::steady_clock;
    auto expired=push({.deadline=Clock::now()}, []{std::abort();});
    CHECK(!expired && expired.status().code==ErrorCode::deadline_exceeded);
    CHECK(!try_get_worker());
    auto invalid=push({.timeout={.thread={.task=-1ms}}}, []{});
    CHECK(!invalid && invalid.status().code==ErrorCode::invalid_configuration);
    auto conflicting=push({.deadline=Clock::now()+1s,.timeout={.thread={.task=1s}}}, []{});
    CHECK(!conflicting && conflicting.status().code==ErrorCode::invalid_configuration);
    auto overflow=push({.timeout={.thread={.task=Clock::duration::max()}}}, []{});
    CHECK(!overflow && overflow.status().code==ErrorCode::invalid_configuration);
    auto unsupported=push({.timeout={.thread={.task=1s}},.timeout_action=TimeoutAction::request_stop}, []{});
    CHECK(!unsupported && unsupported.status().code==ErrorCode::unsupported_feature);
    CHECK(!try_get_worker());
    auto bad_action=push({.timeout={.thread={.task=1s}},.timeout_action=static_cast<TimeoutAction>(99)}, []{});
    CHECK(!bad_action && bad_action.status().code==ErrorCode::invalid_configuration);
    CHECK(start({.max_outstanding=2}));
    std::latch entered(1), release(1);
    std::atomic<int> calls{};
    auto running=push({.timeout={.thread={.task=200ms}}}, [&]{entered.count_down(); release.wait(); ++calls; return 42;});
    CHECK(running); entered.wait();
    auto queued=push({.timeout={.thread={.task=40ms}}}, [&]{++calls;}); CHECK(queued);
    CHECK(!running.wait_until(Clock::now()));
    CHECK(queued.wait_until(Clock::now()+3s)); CHECK(queued.take_result().code==ErrorCode::deadline_exceeded);
    CHECK(running.wait_until(Clock::now()+3s)); CHECK(running.take_result().status().code==ErrorCode::deadline_exceeded);
    CHECK(!push([]{})); CHECK(calls==0);
    release.count_down(); CHECK(stop()); CHECK(calls==1);
    CHECK(start({.max_outstanding=1}));
    auto worker=try_get_worker(); CHECK(worker);
    auto worker_expired=worker.push({.deadline=Clock::now()}, []{std::abort();});
    CHECK(!worker_expired && worker_expired.status().code==ErrorCode::deadline_exceeded);
    std::latch token_entered(1), token_stopped(1), token_release(1);
    auto cooperative=worker.push({.timeout={.thread={.task=200ms}},.timeout_action=TimeoutAction::request_stop}, [&](std::stop_token token){
        std::stop_callback cb(token,[&]{ CHECK(Workers::stop().code==ErrorCode::would_deadlock); CHECK(worker.stop().code==ErrorCode::would_deadlock); token_stopped.count_down(); });
        token_entered.count_down(); token_release.wait(); CHECK(token.stop_requested());
    });
    CHECK(cooperative); token_entered.wait(); token_stopped.wait();
    CHECK(cooperative.take_result().code==ErrorCode::deadline_exceeded);
    CHECK(!worker.push([]{})); token_release.count_down(); CHECK(stop());
    CHECK(start());
    auto fast=push({.timeout={.thread={.task=1h}}}, []{return 7;}); CHECK(fast);
    CHECK(fast.wait_until(Clock::now()+3s)); CHECK(*fast.take_result()==7);
    auto no_deadline=push({.timeout_action=TimeoutAction::request_stop}, [](std::stop_token){});
    CHECK(!no_deadline && no_deadline.status().code==ErrorCode::invalid_configuration);
    auto absolute=push({.deadline=Clock::now()+2s}, []{return 11;});
    CHECK(absolute && absolute.wait_until(Clock::now()+3s)); CHECK(*absolute.take_result()==11);
    CHECK(stop()); // must not wait an hour for completed registrations
    CHECK(start({.max_outstanding=2}));
    std::latch keep_entered(1), keep_release(1);
    auto keep=push({.timeout={.thread={.task=200ms}}}, [&](std::stop_token token){
        keep_entered.count_down(); keep_release.wait(); CHECK(!token.stop_requested());
    });
    CHECK(keep); keep_entered.wait();
    auto cancelled=push({.timeout={.thread={.task=1h}}}, []{std::abort();}); CHECK(cancelled);
    CHECK(cancelled.cancel()); CHECK(cancelled.take_result().code==ErrorCode::cancelled);
    CHECK(keep.wait_until(Clock::now()+3s)); CHECK(keep.take_result().code==ErrorCode::deadline_exceeded);
    CHECK(!push([]{})); keep_release.count_down(); CHECK(stop());
    // Scheduler delay consumes the deadline before the admission claim.
    struct SlowScheduler final : Scheduler {
        worker_selection_t select(std::span<const WorkerCandidate> candidates) override {
            std::this_thread::sleep_for(40ms);
            return candidates.front().worker;
        }
    } slow;
    Components components; components.scheduler=borrow(slow);
    CHECK(start({},std::move(components)));
    auto too_late=push({.timeout={.thread={.task=10ms}}}, []{std::abort();});
    CHECK(!too_late && too_late.status().code==ErrorCode::deadline_exceeded);
    CHECK(stop());
    // Deterministic arbitration when the timer thread is delayed: the
    // dispatch and finish checks also enforce the absolute deadline.
    using Completion=execution::detail::TaskCompletion<int>;
    Completion queued_past(false,Clock::now()-1ms);
    auto qf=queued_past.future(); CHECK(!queued_past.begin());
    CHECK(qf.get().status().code==ErrorCode::deadline_exceeded);
    Completion finishing_late(false,Clock::now()+100ms);
    auto ff=finishing_late.future(); CHECK(finishing_late.begin());
    std::this_thread::sleep_for(120ms);
    finishing_late.finish(execution::Result<int>::from_value(1));
    CHECK(ff.get().status().code==ErrorCode::deadline_exceeded);
    finishing_late.expire(); // duplicate expiration cannot overwrite the result.
    // Expiration and explicit cancellation can contend for the same outcome.
    for (int i=0;i<100;++i) {
        Completion race(true,Clock::now()+1s,TimeoutAction::request_stop);
        auto outcome=race.future(); CHECK(race.begin());
        std::latch go(1);
        Status cancellation;
        std::jthread a([&]{go.wait(); cancellation=race.cancel();});
        std::jthread b([&]{go.wait(); race.expire();});
        go.count_down(); a.join(); b.join();
        auto result=outcome.get();
        CHECK(!result);
        CHECK(result.status().code==(cancellation ? ErrorCode::cancelled : ErrorCode::deadline_exceeded));
        CHECK(race.token().stop_requested());
    }

}
