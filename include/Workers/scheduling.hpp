#pragma once
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <algorithm>

namespace Workers {
// Logical queue priority, not an operating-system scheduling priority.
enum class Priority { low, normal, high };
struct SchedulingOptions {
    Priority priority{Priority::normal};
    std::optional<std::uint64_t> routing_key;
    bool strict_routing{true};
};
namespace detail {
constexpr bool valid_priority(Priority p) noexcept {
    return p == Priority::low || p == Priority::normal || p == Priority::high;
}
constexpr bool has_scheduling(const SchedulingOptions& options) noexcept {
    return options.priority != Priority::normal || options.routing_key.has_value();
}
// CPU list is an ordered, distinct list of lane targets, not a sandbox.
inline bool valid_affinity(std::span<const std::size_t> cpus) noexcept {
    for (auto it = cpus.begin(); it != cpus.end(); ++it)
        if (std::find(cpus.begin(), it, *it) != it) return false;
    return true;
}
} // namespace detail
} // namespace Workers
