#include <Workers/execution/runtime.hpp>
#include <atomic>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <type_traits>

namespace ex = Workers::execution;
#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " << #x << '\n'; std::abort(); } } while (false)

struct Observer final : syerror::TypedErrorHandlerDelegate<ex::ExecutionError> {
    ex::Runtime* runtime{};
    std::atomic<unsigned> calls{};
    bool throws{};
    bool canApply(const ex::ExecutionError& e) const override {
        return e.details.code == ex::ErrorCode::stale_handle;
    }
    void callback(ex::ExecutionError& e) override {
        CHECK(runtime->snapshot(runtime->root()));
        CHECK(e.details.phase == ex::Phase::none);
        ++calls;
        if (throws) throw std::runtime_error("observer failure");
    }
};

int main() {
    static_assert(std::is_trivially_copyable_v<ex::Status>);
    CHECK(!ex::Status{}.error());
    const ex::Status original{ex::ErrorCode::startup_failed, ex::Phase::startup};
    auto diagnostic = original.error();
    CHECK(diagnostic && diagnostic->details.code == original.code);
    CHECK(diagnostic->details.phase == original.phase);
    auto clone = diagnostic->clone();
    auto* typed = dynamic_cast<ex::ExecutionError*>(clone.get());
    CHECK(typed && typed->details.phase == ex::Phase::startup);
    diagnostic->details.code = ex::ErrorCode::component_error;
    CHECK(typed->details.code == ex::ErrorCode::startup_failed);
    CHECK(original.code == ex::ErrorCode::startup_failed);
    ex::Runtime empty;
    CHECK(!empty.snapshot(empty.root()).error());
    auto failed = empty.snapshot(ex::WorkerId{});
    CHECK(!failed && failed.error()->details.code == ex::ErrorCode::stale_handle);
    CHECK(empty.report_error(failed.status()).attempted == 0);
    auto list = std::make_shared<syerror::DelegateList>();
    ex::RuntimeOptions options;
    options.error_handlers = list;
    ex::Runtime runtime(std::move(options));
    CHECK(runtime.report_error(failed.status()).attempted == 0);
    auto bad = std::make_shared<Observer>(); bad->runtime = &runtime; bad->throws = true;
    auto good = std::make_shared<Observer>(); good->runtime = &runtime;
    CHECK(list->add(bad)); CHECK(list->add(good));
    auto status = runtime.start(ex::WorkerId{});
    CHECK(!status && status.code == ex::ErrorCode::stale_handle);
    CHECK(bad->calls == 0 && good->calls == 0); // explicit only
    CHECK(runtime.report_error({}).attempted == 0);
    auto ignored = runtime.report_error(original);
    CHECK(ignored.attempted == 2 && ignored.failed == 0);
    CHECK(good->calls == 0 && bad->calls == 0);
    auto report = runtime.report_error(status);
    CHECK(report.attempted == 2 && report.failed == 1);
    CHECK(good->calls == 1 && bad->calls == 1);
    CHECK(empty.report_error(status).attempted == 0);
    std::thread a([&] { CHECK(runtime.report_error(status).failed == 1); });
    std::thread b([&] { CHECK(runtime.report_error(status).failed == 1); });
    a.join(); b.join();
    CHECK(good->calls == 3 && bad->calls == 3);
    CHECK(runtime.close());
    CHECK(runtime.report_error(status).attempted == 2);
    CHECK(list->remove(bad)); CHECK(list->remove(good));
    CHECK(runtime.report_error(status).attempted == 0);
}
