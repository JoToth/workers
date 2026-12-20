#pragma once

#include <string_view>

namespace Workers::runtime::detail {
// /proc/self/cgroup reports an absolute hierarchy path. Validate components,
// not substrings: a legal cgroup name may contain embedded dots. Do not
// normalize traversal, accept ambiguous separators or interpret escapes.
// Root is allowed here for the legacy parser; native bootstrap rejects it.
static inline bool safe_cgroup_membership_path(std::string_view suffix) noexcept {
  if (suffix.empty() || suffix.front() != '/' || suffix.find('\\') != suffix.npos || suffix.find('\0') != suffix.npos) return false;
  suffix.remove_prefix(1);
  if (suffix.empty()) return true;
  for (;;) {
    const auto end = suffix.find('/');
    const auto component = suffix.substr(0, end);
    if (component.empty() || component == "." || component == "..") return false;
    if (end == suffix.npos) return true;
    suffix.remove_prefix(end + 1);
  }
}
} // namespace Workers::runtime::detail
