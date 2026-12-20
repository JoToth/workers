// Standalone translation unit: emulate the lower-level platform result, not
// the execution-layer status mapping under test. Never link to Workers.
#include <Workers/execution/types.hpp>
#define native_affinity platform_native_affinity_for_test
#include "../../src/worker/native_affinity.hpp"
#undef native_affinity
namespace Workers::detail {
inline NativeAffinityResult native_affinity(const std::vector<std::size_t>&, bool,
                                             std::vector<std::size_t>&) {
    return NativeAffinityResult::unsupported;
}
}
#include "../../src/execution/native_affinity.hpp"
int main() {
    std::vector<std::size_t> effective;
    auto status=Workers::execution::detail::native_affinity({0},true,effective);
    return status.code==Workers::execution::ErrorCode::unsupported_feature &&
           status.phase==Workers::execution::Phase::configuration && effective.empty() ? 0 : 1;
}
