#include <Workers/Workers.hpp>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <latch>
#include <memory>
#include <stop_token>
#include <thread>
#include <stdexcept>
using namespace std::chrono_literals;
#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " << #x << '\n'; std::abort(); } } while (false)
int main() {
    using namespace Workers;
    CHECK(start({.max_outstanding=2}));
    std::latch entered(1), release(1);
    std::atomic<int> calls{};
    auto running=push([&]{ entered.count_down(); release.wait(); return 42; });
    CHECK(running); entered.wait();
    CHECK(running.cancel().code==ErrorCode::unsupported_feature);
    auto queued=push([&]{ ++calls; }); CHECK(queued);
    CHECK(queued.cancel()); CHECK(queued.ready());
    CHECK(queued.wait_until(std::chrono::steady_clock::now()+1s));
    CHECK(queued.take_result().code==ErrorCode::cancelled);
    CHECK(queued.take_result().code==ErrorCode::result_consumed);
    CHECK(queued.cancel().code==ErrorCode::invalid_state);
    auto full=push([]{}); CHECK(!full); CHECK(full.cancel().code==ErrorCode::resource_exhausted);
    release.count_down(); CHECK(running.wait_until(std::chrono::steady_clock::now()+2s));
    CHECK(*running.take_result()==42); CHECK(running.cancel().code==ErrorCode::invalid_state);
    CHECK(stop()); CHECK(calls==0);
    CHECK(start({.max_outstanding=1}));
    std::latch token_entered(1), token_stopped(1), token_release(1);
    auto cooperative=push([&](std::stop_token token){
        std::stop_callback callback(token,[&]{ CHECK(try_get_worker()); token_stopped.count_down(); });
        token_entered.count_down(); token_release.wait(); CHECK(token.stop_requested()); return 7;
    });
    CHECK(cooperative); token_entered.wait();
    CHECK(!cooperative.wait_until(std::chrono::steady_clock::now()));
    auto moved=std::move(cooperative);
    CHECK(cooperative.cancel().code==ErrorCode::result_consumed);
    CHECK(moved.cancel()); token_stopped.wait();
    CHECK(moved.ready()); CHECK(moved.take_result().status().code==ErrorCode::cancelled);
    CHECK(!push([]{}));
    token_release.count_down(); CHECK(stop());
    CHECK(moved.cancel().code==ErrorCode::invalid_state);
    CHECK(start());
    auto worker=create_worker({.thread_type=ThreadType::dedicated}); CHECK(worker);
    auto token_result=worker.push([](std::stop_token token){ CHECK(!token.stop_requested()); return 9; });
    CHECK(token_result.wait_until(std::chrono::steady_clock::now()+2s)); CHECK(*token_result.take_result()==9);
    auto both=worker.push([](auto... args){return sizeof...(args);});
    CHECK(both.wait_until(std::chrono::steady_clock::now()+2s)); CHECK(*both.take_result()==0);
    // A token-aware void callable is also supported, including on the worker handle.
    std::latch void_entered(1), void_release(1);
    auto token_void=worker.push({},[&](std::stop_token token){
        void_entered.count_down(); void_release.wait(); CHECK(token.stop_requested());
    });
    CHECK(token_void); void_entered.wait(); CHECK(token_void.cancel());
    CHECK(token_void.take_result().code==ErrorCode::cancelled); void_release.count_down();
    CHECK(worker.stop());
    CHECK(worker.start());
    // Two cancellation callers may compete; exactly one publishes the outcome.
    for (int i=0;i<100;++i) {
        std::latch started(1), finish(1), go(1);
        auto task=worker.push([&](std::stop_token){started.count_down(); finish.wait(); return 23;});
        CHECK(task); started.wait();
        Status a,b;
        std::jthread first([&]{go.wait(); a=task.cancel();});
        std::jthread second([&]{go.wait(); b=task.cancel();});
        go.count_down(); first.join(); second.join();
        CHECK(bool(a)!=bool(b)); CHECK((a ? b : a).code==ErrorCode::invalid_state);
        CHECK(task.take_result().status().code==ErrorCode::cancelled);
        finish.count_down();
        CHECK(worker.stop()); CHECK(worker.start());
    }
    // Completion and cancellation may race, but cannot overwrite each other.
    for (int i=0;i<100;++i) {
        std::latch entered_race(1), go(1);
        auto task=worker.push([&](std::stop_token){entered_race.count_down(); go.wait(); return 23;});
        CHECK(task); entered_race.wait();
        Status cancellation;
        std::jthread contender([&]{go.wait(); cancellation=task.cancel();});
        go.count_down(); contender.join();
        CHECK(task.wait_until(std::chrono::steady_clock::now()+2s));
        auto outcome=task.take_result();
        if(cancellation) CHECK(outcome.status().code==ErrorCode::cancelled);
        else { CHECK(cancellation.code==ErrorCode::invalid_state); CHECK(outcome && *outcome==23); }
        CHECK(worker.stop()); CHECK(worker.start());
    }
    struct ThrowingMove {
        int moves{}, fail_at;
        explicit ThrowingMove(int fail) : fail_at(fail) {}
        ThrowingMove(ThrowingMove&& other) : moves(other.moves+1), fail_at(other.fail_at) {
            if(moves==fail_at) throw std::runtime_error("result storage failure");
        }
    };
    static_assert(execution::detail::direct_task_storage<void>);
    static_assert(execution::detail::direct_task_storage<int>);
    static_assert(execution::detail::direct_task_storage<std::unique_ptr<int>>);
    static_assert(!execution::detail::direct_task_storage<ThrowingMove>);
    // Fail during Result construction, storage and retrieval. All requests
    // must become ready and remain single-consumption, including under TSan.
    for (int fail_at=1; fail_at<=4; ++fail_at) {
        auto throwing=worker.push([fail_at]{return ThrowingMove{fail_at};});
        CHECK(throwing.wait_until(std::chrono::steady_clock::now()+2s));
        CHECK(throwing.take_result().status().code==ErrorCode::task_failed);
        CHECK(throwing.take_result().status().code==ErrorCode::result_consumed);
    }
    auto successful=worker.push([]{return ThrowingMove{0};});
    CHECK(successful.wait_until(std::chrono::steady_clock::now()+2s));
    auto success=successful.take_result(); CHECK(success && success->moves==4);
    // The indirect-storage path must also preserve non-value outcomes.
    std::latch blocked(1), unblock(1);
    auto blocker=worker.push([&]{blocked.count_down(); unblock.wait();});
    CHECK(blocker); blocked.wait();
    auto cancelled=worker.push([]()->ThrowingMove{std::abort();});
    CHECK(cancelled && cancelled.cancel());
    CHECK(cancelled.take_result().status().code==ErrorCode::cancelled);
    auto expired=worker.push({.timeout={.thread={.task=100ms}}}, []()->ThrowingMove{std::abort();});
    CHECK(expired && expired.wait_until(std::chrono::steady_clock::now()+2s));
    CHECK(expired.take_result().status().code==ErrorCode::deadline_exceeded);
    unblock.count_down(); CHECK(blocker.wait_until(std::chrono::steady_clock::now()+2s));
    CHECK(blocker.take_result());
    auto move_only=worker.push([]{return std::make_unique<int>(17);});
    CHECK(move_only.wait_until(std::chrono::steady_clock::now()+2s));
    auto value=move_only.take_result(); CHECK(value && **value==17);
    auto status_value=worker.push([]{return Status{ErrorCode::cancelled};});
    CHECK(status_value.wait_until(std::chrono::steady_clock::now()+2s));
    auto status_result=status_value.take_result(); CHECK(status_result && status_result->code==ErrorCode::cancelled);
    CHECK(stop());
}
