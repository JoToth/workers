#include <Workers/Workers.hpp>
#include "../../src/execution/cgroup_lifetime.hpp"
#include <cstdlib>
#include <iostream>
#include <type_traits>
using namespace Workers;
#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " << #x << '\n'; std::abort(); } } while(false)
int main() {
    static_assert(std::is_copy_constructible_v<CgroupHandle> && std::is_copy_assignable_v<CgroupHandle>);
    // Exercise the same logical retirement state machine without claiming
    // a kernel cgroup exists in a read-only test environment.
    execution::detail::CgroupLifetime life;
    {
        std::lock_guard lock(life.mutex);
        CHECK(life.status_locked());
        life.acquire_locked(); life.acquire_locked();
        CHECK(life.retire_locked().code==ErrorCode::busy);
        life.release_locked();
        CHECK(life.retire_locked().code==ErrorCode::busy);
        life.release_locked();
        CHECK(life.retire_locked());
        CHECK(life.status_locked().code==ErrorCode::stale_handle);
        CHECK(life.retire_locked().code==ErrorCode::stale_handle);
    }
    CgroupHandle empty;
    CHECK(!empty.specified() && !empty && empty.status().code==ErrorCode::stale_handle);
    auto failed=open_cgroup({.path="relative",.maximum_memory_bytes=4096});
#if WORKERS_ENABLE_PROCESS_RUNTIME
    CHECK(failed.status().code==ErrorCode::invalid_configuration);
#else
    CHECK(failed.status().code==ErrorCode::unsupported_feature);
#endif
    CHECK(failed.specified() && !failed);
    auto copy=failed;
    CHECK(copy.remove().code==failed.status().code);
    bool ran=false;
    auto denied=create_worker({.cgroup=copy}, [&] { ran=true; });
    CHECK(!denied && denied.status().code==failed.status().code && !ran);
    // Failure did not initialize or poison the execution service.
    auto normal=create_worker({.cgroup=empty}, [&] { ran=true; });
    CHECK(normal); CHECK(normal.stop()); CHECK(normal.remove()); CHECK(stop());
}
