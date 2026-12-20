#pragma once
#include <vector>
#include <cstddef>
#if defined(__linux__)
#include <sched.h>
#endif
namespace Workers::detail {
enum class NativeAffinityResult { ok, invalid, failed, unsupported };
using AffinityMembers = std::vector<std::vector<std::size_t>>;
// Apply to a current thread (id 0) or a gated child PID. The kernel can
// intersect a requested mask with its cpuset. Never accept a wider mask.
inline NativeAffinityResult native_affinity(const std::vector<std::size_t>& requested, bool strict,
                              std::vector<std::size_t>& effective, int id = 0) {
#if defined(__linux__)
    constexpr auto failed = NativeAffinityResult::failed;
    cpu_set_t wanted, actual;
    CPU_ZERO(&wanted);
    for (auto cpu : requested) {
        if (cpu >= CPU_SETSIZE) return NativeAffinityResult::invalid;
        CPU_SET(cpu, &wanted);
    }
    if ((!requested.empty() && ::sched_setaffinity(id, sizeof(wanted), &wanted) != 0) ||
        ::sched_getaffinity(id, sizeof(actual), &actual) != 0 || !CPU_COUNT(&actual)) return failed;
    if (!requested.empty()) {
        cpu_set_t intersection;
        CPU_AND(&intersection, &wanted, &actual);
        if (!CPU_EQUAL(&intersection, &actual) || (strict && !CPU_EQUAL(&wanted, &actual))) return failed;
    }
    effective.clear();
    for (std::size_t cpu = 0; cpu < CPU_SETSIZE; ++cpu)
        if (CPU_ISSET(cpu, &actual)) effective.push_back(cpu);
    return NativeAffinityResult::ok;
#else
    (void)strict; (void)effective; (void)id;
    return requested.empty() ? NativeAffinityResult::ok : NativeAffinityResult::unsupported;
#endif
}
}
