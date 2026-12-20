// Standalone executable that checks exactly the Slice 01 contract without
// needing Catch2 installed. This is a runtime RED proof, not a substitute for
// the registered Catch2 contract test during full qualification.
#include <Workers/process/process_pool.hpp>
#include <cstdio>
#include <vector>

int main() {
    using namespace Workers::process;
    ProcessPool pool(std::vector<ProcessSpec>{});
    const auto observed = pool.start().code;
    if (observed != ErrorCode::invalid_configuration) {
        std::fprintf(stderr,
                     "SLICE01 RED: FAIL: zero-slot start() returned error code %d, expected invalid_configuration (%d)\n",
                     static_cast<int>(observed),
                     static_cast<int>(ErrorCode::invalid_configuration));
        return 1;
    }
    std::puts("SLICE01: PASS: zero slots rejected");
    return 0;
}
