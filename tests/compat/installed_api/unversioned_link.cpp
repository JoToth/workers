#include <Workers/worker/affinity.hpp>
#include <dlfcn.h>
#include <filesystem>
#include <iostream>

int main(int argc, char** argv) {
    if (argc != 2 || Workers::Worker::logical_cpu_count() == 0) return 1;
    Dl_info info{};
    if (!dladdr(reinterpret_cast<const void*>(&Workers::Worker::logical_cpu_count), &info)) return 2;
    std::error_code ec;
    if (!info.dli_fname || !std::filesystem::equivalent(info.dli_fname, argv[1], ec) || ec) {
        std::cerr << "-lWorkers resolved a different library\n";
        return 3;
    }
    return 0;
}
