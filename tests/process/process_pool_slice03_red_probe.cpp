#include <Workers/process/process_pool.hpp>
#include "process_pool_slice03_observer.hpp"
#include <chrono>
#include <cstdio>
#include <vector>
using namespace Workers::process;
int main(int argc, char** argv) {
    if (argc != 2) return 64;
    ProcessSpec spec; spec.legacy_request_reply = true;
    spec.executable = argv[1];
    spec.arguments = {"echo"};
    spec.startup_timeout = std::chrono::milliseconds{1000};
    slice03::ChildCleanup cleanup(spec.executable);
    ProcessPool pool(std::vector<ProcessSpec>{spec});
    if (pool.start().code != ErrorCode::none) {
        std::fprintf(stderr, "SLICE03 unexpected failure: start() did not succeed\n");
        return 65;
    }
    const auto child = slice03::find_live_child(cleanup.before, spec.executable);
    if (!child) {
        std::fprintf(stderr, "SLICE03 RED: FAIL: start() returned success without launching a real observable child\n");
        return 1;
    }
    if (::kill(*child, 0) != 0) return 66;
    std::puts("SLICE03 GREEN: PASS: real child observed");
    return 0;
}
