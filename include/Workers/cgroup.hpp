#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <vector>
#include <cstddef>
#include <memory>
namespace syerror { class DelegateList; }

namespace Workers::execution {
enum class CgroupMode { domain, threaded };
// Configuration for acquiring an externally managed cgroup v2 group. The manager must keep
// membership and limits stable for the worker lifetime. This is resource
// containment, not a sandbox. At least one finite limit must be specified.
struct CgroupOptions {
    std::string path;
    std::optional<std::uint64_t> maximum_memory_bytes;
    std::optional<std::uint64_t> maximum_processes;
    std::optional<std::uint64_t> cpu_quota_us;
    std::uint64_t cpu_period_us{100000};
    CgroupMode mode{CgroupMode::domain};
    std::vector<std::size_t> cpus;
    bool strict_affinity{false};
    std::shared_ptr<syerror::DelegateList> error_handlers;
};
} // namespace Workers::execution
