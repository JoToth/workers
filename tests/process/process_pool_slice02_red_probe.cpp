// Standalone parity probe for Slice 02; Catch2 is authoritative on the host.
#include <Workers/process/process_pool.hpp>
#include <cstdio>
#include <vector>
int main() {
    using namespace Workers::process;
    ProcessSpec missing; missing.legacy_request_reply = true;
    missing.executable = "/__workers_tdd_missing_binary__/not-a-worker";
    ProcessPool pool(std::vector<ProcessSpec>{missing});
    const auto got = pool.start().code;
    if (got != ErrorCode::spawn_failed) {
        std::fprintf(stderr, "SLICE02 RED: FAIL: nonexistent executable returned %d, expected spawn_failed (%d)\n", static_cast<int>(got), static_cast<int>(ErrorCode::spawn_failed));
        return 1;
    }
    std::puts("SLICE02: PASS: nonexistent executable was rejected");
    return 0;
}
