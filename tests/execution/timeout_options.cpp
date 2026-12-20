#include <Workers/Workers.hpp>
#include <latch>
#include <iostream>
#include <cstdlib>
#include <limits>
using namespace Workers;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " << #x << '\n'; std::abort(); } } while (false)
static_assert(!timeout{}.specified());
static_assert(timeout{timeout::off}.specified() && timeout{timeout::off}.disabled());
static_assert(timeout{0ms}.disabled() && timeout{0ms}.valid());
static_assert(timeout{1s}.duration_value() == 1s);
static_assert(!timeout{-1ms}.valid());
static_assert(!timeout{Clock::duration::max()}.valid());
static_assert(!timeout{std::chrono::duration<double>{std::numeric_limits<double>::quiet_NaN()}}.valid());
static_assert(timeout{std::chrono::duration<double,std::nano>{0.5}}.duration_value() == 1ns);
int main(int argc, char**) {
    if (argc > 1) {
        // First create_worker is a worker setting, not a global override.
        auto first=create_worker({.timeout={.thread={.task=20ms}}}); CHECK(first);
        std::latch entered(1), release(1);
        auto global=push([&]{ entered.count_down(); release.wait(); return 17; }); CHECK(global); entered.wait();
        CHECK(!global.wait_until(Clock::now()+80ms)); release.count_down();
        CHECK(global.wait_until(Clock::now()+2s) && *global.take_result()==17);
        CHECK(stop()); return 0;
    }
    CHECK(!push({.timeout={.process={.request=1s}}}, []{}));
    CHECK(!try_get_worker());
    CHECK(!push({.timeout={.transport={.frame=timeout::off}}}, []{}));
    CHECK(!try_get_worker());
    CHECK(!push({.timeout_action=TimeoutAction::request_stop}, [](std::stop_token){}));
    CHECK(!try_get_worker());
    CHECK(!push({.timeout_action=static_cast<TimeoutAction>(99)}, []{}));
    CHECK(!try_get_worker());
    CHECK(!start({.timeout={.thread={.task=-1ms}}})); CHECK(stop());
    CHECK(!start({.timeout={.process={.startup=1s}}})); CHECK(stop());
    CHECK(start({.max_outstanding=4,.timeout={.thread={.task=50ms}}}));
    std::latch entered(1), release(1);
    auto inherited=push([&]{ entered.count_down(); release.wait(); }); CHECK(inherited); entered.wait();
    auto off=push({.timeout={.thread={.task=timeout::off}}}, []{return 11;}); CHECK(off);
    auto zero=push({.timeout={.thread={.task=0ms}}}, []{return 12;}); CHECK(zero);
    auto explicit_limit=push({.timeout={.thread={.task=10ms}}}, []{std::abort();}); CHECK(explicit_limit);
    CHECK(inherited.wait_until(Clock::now()+2s)); CHECK(inherited.take_result().code==ErrorCode::deadline_exceeded);
    CHECK(explicit_limit.wait_until(Clock::now()+2s)); CHECK(explicit_limit.take_result().code==ErrorCode::deadline_exceeded);
    CHECK(!off.ready() && !zero.ready()); release.count_down();
    CHECK(off.wait_until(Clock::now()+2s) && *off.take_result()==11);
    CHECK(zero.wait_until(Clock::now()+2s) && *zero.take_result()==12);
    auto worker=create_worker({.thread_type=ThreadType::dedicated,.timeout={.thread={.task=timeout::off}}}); CHECK(worker);
    std::latch entered2(1), release2(1);
    auto own_default=worker.push([&]{ entered2.count_down(); release2.wait(); return 13; }); CHECK(own_default); entered2.wait();
    CHECK(!own_default.wait_until(Clock::now()+100ms)); release2.count_down();
    CHECK(own_default.wait_until(Clock::now()+2s) && *own_default.take_result()==13);
    auto conflicting=push({.deadline=Clock::now()+1s,.timeout={.thread={.task=timeout::off}}}, []{});
    CHECK(!conflicting && conflicting.status().code==ErrorCode::invalid_configuration);
    CHECK(stop());
    // Advanced API honors the same service/worker defaults and explicit zero.
    namespace ex=Workers::execution;
    ex::RuntimeOptions cfg; cfg.default_task_timeout=20ms;
    ex::Runtime runtime(std::move(cfg));
    auto bad_action=runtime.push({.timeout_action=static_cast<TimeoutAction>(99)}, []{});
    CHECK(!bad_action && bad_action.status().code==ErrorCode::invalid_configuration);
    auto id=runtime.create_worker(ex::WorkerPlan::local(runtime.root())); CHECK(id); CHECK(runtime.start(*id));
    std::latch running(1), finish(1);
    auto result=runtime.push([&]{running.count_down();finish.wait();}); CHECK(result); running.wait();
    CHECK(result->wait_until(Clock::now()+2s)); CHECK(result->take_result().code==ErrorCode::deadline_exceeded);
    auto disabled=runtime.push({.worker=*id,.timeout=0ms},[]{return 18;}); CHECK(disabled);
    finish.count_down(); CHECK(disabled->wait_until(Clock::now()+2s)); CHECK(*disabled->take_result()==18);
    CHECK(runtime.close());
}
