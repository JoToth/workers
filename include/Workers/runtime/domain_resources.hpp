#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>

namespace Workers::runtime {

// Logical capacity envelopes. Not an OS-enforced sandbox or cgroup limit.
// Depth is absolute (host root = 0). Other limits apply to each subtree.
struct ResourceLimits {
  std::size_t max_depth = std::numeric_limits<std::size_t>::max();
  std::size_t max_children = std::numeric_limits<std::size_t>::max();
  std::size_t max_descendants = std::numeric_limits<std::size_t>::max();
  std::uint64_t max_reserved_bytes = std::numeric_limits<std::uint64_t>::max();
  std::uint64_t max_reserved_processes = std::numeric_limits<std::uint64_t>::max();
};

struct ResourceAmounts {
  std::uint64_t bytes = 0;
  std::uint64_t processes = 0;
  friend bool operator==(ResourceAmounts, ResourceAmounts) = default;
};

} // namespace Workers::runtime
