#include <Workers/Workers.hpp>
#include <atomic>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <latch>
#include <thread>
#include <string_view>
using namespace std::chrono_literals;
#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " << #x << '\n'; std::abort(); } } while(false)

template<class T> auto finish(Workers::Request<T>& task) {
    CHECK(task.wait_until(std::chrono::steady_clock::now()+5s));
    return task.take_result();
}
namespace {
std::atomic<bool> teardown_done{};
void check_teardown() { CHECK(teardown_done.load()); }
struct MoveFailure {
    std::shared_ptr<std::atomic<bool>> fail;
    explicit MoveFailure(std::shared_ptr<std::atomic<bool>> flag):fail(std::move(flag)){}
    MoveFailure(MoveFailure&& other):fail(other.fail) {
        if (fail->load()) throw std::runtime_error("result move failure");
    }
    MoveFailure& operator=(MoveFailure&&)=default;
};
struct Factory final : Workers::ExecutionFactory {
    struct Lease final : Workers::LocalExecutionLease {
        Factory& f;
        explicit Lease(Factory& owner):f(owner){}
        Workers::ThreadType thread_type() const noexcept override {return Workers::ThreadType::pooled;}
        Workers::Status start() override {
            if (f.block) {f.entered.count_down(); f.release.wait();}
            if (f.fail_start) return {Workers::ErrorCode::startup_failed};
            return {};
        }
        Workers::Status stop() override {
            if (f.fail_stop) return {Workers::ErrorCode::termination_failed};
            return {};
        }
        Workers::Status enqueue(std::packaged_task<void()> task) override {++f.executed; task(); return {};}
    };
    bool block{}, fail_start{}, fail_stop{};
    int executed{};
    std::latch entered{1}, release{1};
    Workers::Status validate(const Workers::execution::ContextSpec&) override {return {};}
    Workers::lease_provision_t provision(const Workers::execution::ContextSpec&) override {
        return std::unique_ptr<Workers::ExecutionLease>(std::make_unique<Lease>(*this));
    }
};
}
int main(int argc, char** argv) {
    using namespace Workers;
    if (argc > 1 && std::string_view(argv[1])=="initial-create") {
        auto w=Workers::create_worker({.thread_type=ThreadType::dedicated}); CHECK(w);
        CHECK(!Workers::try_get_worker({.thread_type=ThreadType::pooled}));
        auto result=w.push([]{return 17;}); CHECK(result); CHECK(*finish(result)==17);
        CHECK(Workers::stop()); return 0;
    }
    if (argc > 1 && std::string_view(argv[1])=="initial-options") {
        CHECK(!Workers::push({.lanes=0}, []{}));
        CHECK(!Workers::push({.lanes=2,.thread_type=ThreadType::dedicated}, []{}));
        CHECK(!Workers::push({.thread_type=static_cast<ThreadType>(99)}, []{}));
        CHECK(!Workers::push({.lanes=65}, []{}));
        CHECK(!Workers::try_get_worker());
        auto task=Workers::push({.thread_type=ThreadType::dedicated}, []{return 1;}); CHECK(task); CHECK(*finish(task)==1);
        CHECK(!Workers::try_get_worker({.thread_type=ThreadType::pooled}));
        CHECK(Workers::stop()); return 0;
    }
    if (argc > 1) {
        CHECK(std::atexit(check_teardown)==0);
        auto task=Workers::push([] {teardown_done.store(true);}); CHECK(task);
        return 0;
    }
    CHECK(Workers::try_get_worker().status().code==ErrorCode::worker_unavailable);
    CHECK(!Workers::report_error({ErrorCode::task_failed}));
    CHECK(!Workers::push({.placement=Placement::child}, [] {std::abort();}));
    CHECK(!Workers::try_get_worker()); // rejected push did not initialize
    auto task=Workers::push([] { return 42; });
    CHECK(task); auto answer=finish(task); CHECK(answer && *answer==42);
    auto worker=Workers::try_get_worker(); CHECK(worker);
    CHECK(Workers::start().code==ErrorCode::invalid_state);
    CHECK(Workers::report_error({ErrorCode::task_failed}));
    CHECK(Workers::create_worker({.lanes=0}).status().code==ErrorCode::invalid_configuration);
    CHECK(Workers::create_worker({.lanes=65}).status().code==ErrorCode::invalid_configuration);
#if !WORKERS_ENABLE_PROCESS_RUNTIME
    CHECK(Workers::create_worker({.placement=Placement::child}).status().code==ErrorCode::unsupported_feature);
#endif
    CHECK(!Workers::try_get_worker({.thread_type=ThreadType::dedicated}));
    CHECK(!worker.push({.lanes=3}, []{}));
    auto named=[] { return 11; };
    auto named_result=worker.push(named); CHECK(named_result); CHECK(*finish(named_result)==11);
    auto moved=worker.push([p=std::make_unique<int>(13)]() mutable {return std::move(p);});
    CHECK(moved); auto outcome=finish(moved); CHECK(outcome && **outcome==13);
    auto dedicated=Workers::create_worker({.lanes=1,.thread_type=ThreadType::dedicated}); CHECK(dedicated);
    auto selected=Workers::try_get_worker({.thread_type=ThreadType::dedicated}); CHECK(selected);
    auto f=Workers::push({.thread_type=ThreadType::dedicated}, [] {return 9;}); CHECK(f); CHECK(*finish(f)==9);
    auto denied=Workers::push({.isolation=IsolationRequirement::required}, [] {std::abort();});
    CHECK(!denied && denied.status().code==ErrorCode::unsupported_feature && denied.error());
    CHECK(!denied.ready()); CHECK(denied.take_result().code==ErrorCode::unsupported_feature);
    auto fail=worker.push([]()->int {throw 1;}); CHECK(fail); CHECK(finish(fail).status().code==ErrorCode::task_failed);
    auto fail_move=std::make_shared<std::atomic<bool>>(false);
    auto fragile=worker.push([fail_move] {return MoveFailure(fail_move);}); CHECK(fragile);
    CHECK(fragile.wait_until(std::chrono::steady_clock::now()+5s)); fail_move->store(true);
    CHECK(fragile.take_result().status().code==ErrorCode::task_failed);
    auto rejected_typed=Workers::push({.isolation=IsolationRequirement::required}, [] {return 1;});
    CHECK(!rejected_typed && rejected_typed.take_result().status().code==ErrorCode::unsupported_feature);
    CHECK(dedicated.stop()); CHECK(dedicated); CHECK(dedicated.start());
    CHECK(dedicated.stop()); CHECK(dedicated.remove()); CHECK(!dedicated); CHECK(dedicated.error());
    CHECK(!dedicated.start()); CHECK(!dedicated.stop()); CHECK(!dedicated.remove());
    CHECK(!dedicated.push([]{}));
    auto self=worker.push([] {return Workers::stop();}); CHECK(self); auto self_result=finish(self); CHECK(self_result && self_result->code==ErrorCode::would_deadlock);
    CHECK(Workers::stop()); CHECK(!worker); CHECK(!Workers::push([]{}));
    CHECK(Workers::start({.lanes=2})); CHECK(!worker);
    auto a=Workers::push([]{}); CHECK(a);
    auto moved_ticket=std::move(a); CHECK(!a); CHECK(moved_ticket); CHECK(finish(moved_ticket));
    auto another=Workers::push([]{}); CHECK(another); another=std::move(another); CHECK(another);
    moved_ticket=std::move(another); CHECK(!another); CHECK(finish(moved_ticket));
    CHECK(Workers::stop()); CHECK(Workers::stop());
    Components invalid; invalid.max_depth=0;
    CHECK(Workers::start({}, std::move(invalid)).code==ErrorCode::invalid_configuration);
    Factory factory;
    Components components; components.host_factory=borrow(factory);
    factory.block=true;
    Status started;
    std::thread starter([&] {started=Workers::start({},std::move(components));});
    factory.entered.wait();
    CHECK(Workers::start().code==ErrorCode::busy);
    CHECK(Workers::stop().code==ErrorCode::busy);
    CHECK(Workers::try_get_worker().status().code==ErrorCode::busy);
    CHECK(Workers::push([]{}).status().code==ErrorCode::busy);
    factory.release.count_down(); starter.join(); CHECK(started); factory.block=false;
    auto custom=Workers::push([] {return 19;}); CHECK(custom); CHECK(*finish(custom)==19); CHECK(factory.executed==1);
    auto custom_worker=Workers::try_get_worker(); CHECK(custom_worker);
    factory.fail_start=true;
    CHECK(Workers::create_worker().status().code==ErrorCode::startup_failed);
    factory.fail_start=false;
    factory.fail_stop=true;
    CHECK(!Workers::stop()); CHECK(!custom_worker); CHECK(!custom_worker.push([]{}));
    CHECK(!Workers::push([]{})); CHECK(!Workers::start());
    factory.fail_stop=false; CHECK(Workers::stop());
    // A failed default startup cannot lead to a silently substituted backend.
    Components failed; failed.host_factory=borrow(factory); factory.fail_start=true;
    CHECK(!Workers::start({},std::move(failed))); CHECK(!Workers::push([]{}));
    CHECK(Workers::stop());
    ThreadPool pool({.thread_count=1}); CHECK(pool.push([]{})); CHECK(pool.drain());
#if defined(WORKERS_ENABLE_PROCESS_RUNTIME) && WORKERS_ENABLE_PROCESS_RUNTIME
    static_assert(std::is_same_v<ProcessWorker, Workers::process::ProcessWorker>);
    static_assert(std::is_same_v<Isolation, Workers::runtime::LinuxIsolation>);
#endif
}
