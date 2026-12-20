// Standalone fixture: substitute the pool dependency, retaining the actual
// startup algorithm and its failure status. No installed code is modified.
#include <Workers/execution/types.hpp>
#include <Workers/worker/thread_pool.hpp>
#include <atomic>
#include <optional>
namespace Workers::Worker {
struct MockThreadPool {
    explicit MockThreadPool(ThreadPoolOptions) {}
    std::atomic<std::size_t> outstanding_{0};
    std::size_t worker_count() const { return 1; }
    std::optional<std::size_t> try_get_worker(std::size_t i) { return i; }
    template<class F> bool submit_to(std::size_t, F&&) { ++attempts; return false; }
    inline static int attempts=0;
};
}
#define ThreadPool MockThreadPool
#include "../../src/execution/host_lane_startup.hpp"
#undef ThreadPool
int main() {
    using namespace Workers::execution;
    bool initialized=false, verified=false;
    auto result=detail::start_host_lanes({},[&](std::size_t) -> Status { initialized=true; return {}; },
        [&]() -> Status { verified=true; return {}; });
    return !result && result.status().code==ErrorCode::startup_failed &&
        result.status().phase==Phase::startup && !initialized && !verified &&
        Workers::Worker::MockThreadPool::attempts==1 ? 0 : 1;
}
