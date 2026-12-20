#include <Workers/Workers.hpp>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <thread>
using namespace Workers;
using namespace std::chrono_literals;
#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " << #x << '\n'; std::abort(); } } while(false)
template<class T> concept HasExecutable = requires(T t) { t.executable; };
template<class T> concept HasArguments = requires(T t) { t.arguments; };
static_assert(!HasExecutable<WorkerOptions> && !HasArguments<WorkerOptions>);
int main() {
    CHECK(create_worker({.placement=Placement::child}, [](std::stop_token) { std::abort(); }).status().code == ErrorCode::unsupported_feature);
#if !WORKERS_ENABLE_PROCESS_RUNTIME
    CHECK(create_worker({.placement=Placement::child}, [] { std::abort(); }).status().code == ErrorCode::unsupported_feature);
#endif
    CHECK(!try_get_worker());
    CHECK(create_worker({.lanes=2}, [] { std::abort(); }).status().code == ErrorCode::unsupported_feature);
    CHECK(!try_get_worker());
    CHECK(create_worker({.isolation=IsolationRequirement::required}, [] { std::abort(); }).status().code==ErrorCode::unsupported_feature);
    CHECK(!try_get_worker());
    std::atomic<int> runs{};
    std::atomic<bool> entered{}, self_check{}, self_done{};
    const auto caller = std::this_thread::get_id();
    auto body = create_worker({.thread_type=ThreadType::dedicated}, [&, value=std::make_unique<int>(3)](std::stop_token token) {
        CHECK(std::this_thread::get_id() != caller);
        ++runs; CHECK(*value==3);
        entered=true;
        while (!self_check && !token.stop_requested()) std::this_thread::sleep_for(1ms);
        if (!token.stop_requested()) { CHECK(Workers::stop().code==ErrorCode::would_deadlock); self_done=true; }
        while (!token.stop_requested()) std::this_thread::sleep_for(1ms);
    });
    CHECK(body);
    auto until=std::chrono::steady_clock::now()+3s;
    while (!entered && std::chrono::steady_clock::now()<until) std::this_thread::sleep_for(1ms);
    CHECK(entered); self_check=true; while (!self_done && std::chrono::steady_clock::now()<until) std::this_thread::sleep_for(1ms); CHECK(self_done); CHECK(body.body_result() && !*body.body_result());
    CHECK(try_get_worker({.thread_type=ThreadType::dedicated}));
    CHECK(!body.push([]{std::abort();})); CHECK(!push([]{std::abort();}));
    auto local=create_worker(); CHECK(local); auto task=push([]{return 42;}); CHECK(task); CHECK(task.wait_until(std::chrono::steady_clock::now()+2s)); CHECK(*task.take_result()==42);
    CHECK(body.stop()); CHECK(body.body_result() && *body.body_result() && **body.body_result());
    self_check=false; CHECK(body.start()); CHECK(body.stop()); CHECK(runs==2); CHECK(body.remove()); CHECK(!body.body_result());
    auto failure=create_worker({}, [] { throw 7; }); CHECK(failure);
    CHECK(failure.stop()); CHECK(failure.body_result().value()->code==ErrorCode::task_failed); CHECK(failure.remove());
    CHECK(local.body_result().status().code==ErrorCode::unsupported_feature);
    // Normal return is distinct from handle validity and physical retirement.
    auto finished=create_worker({.thread_type=ThreadType::dedicated}, [] {}); CHECK(finished);
    until=std::chrono::steady_clock::now()+3s;
    while (finished.body_result() && !*finished.body_result() && std::chrono::steady_clock::now()<until)
        std::this_thread::sleep_for(1ms);
    CHECK(finished.body_result() && *finished.body_result() && **finished.body_result());
    CHECK(finished && !try_get_worker({.thread_type=ThreadType::dedicated}));
    CHECK(finished.start().code==ErrorCode::invalid_state); CHECK(finished.stop()); CHECK(finished.remove());
    // Stop callbacks execute without a record mutex and cannot self-join.
    std::atomic<bool> registered{}, callback_done{};
    auto cooperative=create_worker({}, [&](std::stop_token token) {
        std::stop_callback callback(token,[&]{ CHECK(Workers::stop().code==ErrorCode::would_deadlock); callback_done=true; });
        registered=true;
        while (!callback_done) std::this_thread::sleep_for(1ms);
    });
    CHECK(cooperative);
    until=std::chrono::steady_clock::now()+3s;
    while (!registered && std::chrono::steady_clock::now()<until) std::this_thread::sleep_for(1ms);
    CHECK(registered); CHECK(cooperative.stop()); CHECK(callback_done); CHECK(cooperative.remove());
    // Owned, reusable arguments; references must be explicit.
    std::atomic<int> sum{};
    int input=5;
    auto with_args=create_worker({}, [](int x, std::atomic<int>& out, std::unique_ptr<int>& y) {
        out=x+*y;
    }, input, std::ref(sum), std::make_unique<int>(7));
    CHECK(with_args); CHECK(with_args.stop()); CHECK(sum==12);
    input=99; sum=0; CHECK(with_args.start()); CHECK(with_args.stop()); CHECK(sum==12);
    CHECK(with_args.remove());
    auto token_args=create_worker({}, [](std::stop_token token, std::atomic<int>& out, int x) {
        while (!token.stop_requested()) std::this_thread::sleep_for(1ms);
        out=x;
    }, std::ref(sum), 27);
    CHECK(token_args); CHECK(token_args.stop()); CHECK(sum==27); CHECK(token_args.remove());
    // Generic plain signatures still win; no unsolicited token.
    auto generic=create_worker({}, [&](auto value) { sum=value; }, 31);
    CHECK(generic); CHECK(generic.stop()); CHECK(sum==31); CHECK(generic.remove());
    struct CopyOnly {
        int value;
        explicit CopyOnly(int n) : value(n) {}
        CopyOnly(const CopyOnly&) = default;
        CopyOnly(CopyOnly&&) = delete;
    };
    struct CopyOnlyBody {
        std::atomic<int>& result;
        explicit CopyOnlyBody(std::atomic<int>& r) : result(r) {}
        CopyOnlyBody(const CopyOnlyBody&) = default;
        CopyOnlyBody(CopyOnlyBody&&) = delete;
        void operator()(const CopyOnly& value) { result=value.value; }
    };
    CopyOnly argument(36); CopyOnlyBody callable(sum);
    auto copyable=create_worker({}, callable, argument);
    CHECK(copyable); CHECK(copyable.stop()); CHECK(sum==36); CHECK(copyable.remove());
    CHECK(stop());
}
