#pragma once

#include "cgroup_membership_path.hpp"
#include <cerrno>
#include <charconv>
#include <cstdint>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>
#include <utility>
#include <fcntl.h>
#include <linux/magic.h>
#include <sys/stat.h>
#include <sys/vfs.h>

namespace Workers::runtime::detail {
namespace {
// Mountinfo paths are escaped by the kernel. Until the escaped-path contract
// is added, reject those records instead of treating escapes as literal names.
struct CgroupMount {
  std::uint64_t id{};
  std::string root;
  std::string target;
};
struct CgroupLocation {
  std::string hierarchy;
  std::string path;
  struct statx identity{};
};

static inline int unified_membership(std::istream& input, std::string& path) {
  std::string line;
  while (std::getline(input, line)) {
    if (!line.starts_with("0::/")) continue;
    const std::string_view suffix(line.data() + 3, line.size() - 3);
    if (!safe_cgroup_membership_path(suffix)) return EPERM;
    path = suffix;
    return 0;
  }
  return ENOENT;
}

static inline bool path_contains(std::string_view root, std::string_view path) noexcept {
  return root == path || (path.starts_with(root) &&
      (root == "/" || (path.size() > root.size() && path[root.size()] == '/')));
}

static inline std::string translate_cgroup_path(std::string_view root, std::string_view target,
                                                std::string_view path) {
  if (!path_contains(root, path)) return {};
  if (root == path) return std::string(target);
  const auto suffix = path.substr(root == "/" ? 0 : root.size());
  return target == "/" ? std::string(suffix) : std::string(target) + std::string(suffix);
}

static inline std::vector<CgroupMount> parse_cgroup_mounts(std::istream& input) {
  std::vector<CgroupMount> result;
  std::string line;
  while (std::getline(input, line)) {
    std::istringstream fields(line);
    std::string id, parent, dev, root, target, options, field;
    if (!(fields >> id >> parent >> dev >> root >> target >> options)) continue;
    while (fields >> field && field != "-") {}
    std::string source, super_options;
    if (!(fields >> field >> source >> super_options) || field != "cgroup2") continue;
    if (!safe_cgroup_membership_path(root) || !safe_cgroup_membership_path(target)) continue;
    std::uint64_t number{};
    const auto parsed = std::from_chars(id.data(), id.data() + id.size(), number);
    if (parsed.ec != std::errc{} || parsed.ptr != id.data() + id.size() || number == 0) continue;
    result.push_back({number, std::move(root), std::move(target)});
  }
  return result;
}

// Verify the effective VFS mount, not just a mountinfo record. Hidden/stacked
// mounts, tmpfs masks and nested mounts must not be used by accident.
static inline bool effective_cgroup_directory(const std::string& path, std::uint64_t id,
                                              struct statx& identity) noexcept {
  struct statfs fs{};
  return ::statx(AT_FDCWD, path.c_str(), AT_SYMLINK_NOFOLLOW,
                 STATX_TYPE | STATX_INO | STATX_MNT_ID, &identity) == 0 &&
         (identity.stx_mask & (STATX_TYPE | STATX_INO | STATX_MNT_ID)) ==
             (STATX_TYPE | STATX_INO | STATX_MNT_ID) &&
         S_ISDIR(identity.stx_mode) && identity.stx_mnt_id == id &&
         ::statfs(path.c_str(), &fs) == 0 && fs.f_type == CGROUP2_SUPER_MAGIC;
}

static inline bool same_cgroup_inode(const struct statx& a, const struct statx& b) noexcept {
  return a.stx_ino == b.stx_ino && a.stx_dev_major == b.stx_dev_major &&
         a.stx_dev_minor == b.stx_dev_minor;
}

// Check that the opened native transaction directory is the discovered inode
// on the same effective mount, before any mutation.
static inline int verify_pinned_cgroup(int fd, const struct statx& expected) noexcept {
  struct statx opened{};
  if (::statx(fd, "", AT_EMPTY_PATH, STATX_INO | STATX_MNT_ID, &opened) != 0) return errno;
  if ((opened.stx_mask & (STATX_INO | STATX_MNT_ID)) != (STATX_INO | STATX_MNT_ID) ||
      opened.stx_mnt_id != expected.stx_mnt_id || !same_cgroup_inode(opened, expected)) return ESTALE;
  return 0;
}

static inline int resolve_cgroup_membership(const std::vector<CgroupMount>& mounts,
                                           const std::string& member, CgroupLocation& result) {
  const CgroupMount* best = nullptr;
  for (const auto& mount : mounts) {
    auto path = translate_cgroup_path(mount.root, mount.target, member);
    struct statx identity{};
    if (path.empty() || !effective_cgroup_directory(path, mount.id, identity)) continue;
    if (best && !same_cgroup_inode(result.identity, identity)) return ESTALE;
    // Prefer a usable conventional view where equally specific; otherwise
    // prefer the most specific root. Equivalent aliases have the same inode.
    if (!best || mount.root.size() > best->root.size() ||
        (mount.root.size() == best->root.size() && mount.target == "/sys/fs/cgroup")) {
      result = {member, std::move(path), identity};
      best = &mount;
    }
  }
  return best ? 0 : ENOTSUP;
}

static inline int current_cgroup_location(CgroupLocation& result) {
  std::ifstream membership("/proc/self/cgroup");
  std::string member;
  if (const int error = unified_membership(membership, member)) return error;
  std::ifstream mountinfo("/proc/self/mountinfo");
  return resolve_cgroup_membership(parse_cgroup_mounts(mountinfo), member, result);
}

static inline bool visible_cgroup_mounts(const std::vector<CgroupMount>& mounts) {
  for (const auto& mount : mounts) {
    struct statx identity{};
    struct stat marker{};
    if (effective_cgroup_directory(mount.target, mount.id, identity) &&
        ::stat((mount.target + "/cgroup.controllers").c_str(), &marker) == 0) return true;
  }
  return false;
}

static inline bool cgroup_interface_visible() {
  std::ifstream mountinfo("/proc/self/mountinfo");
  return visible_cgroup_mounts(parse_cgroup_mounts(mountinfo));
}

// Reverse-map the selected canonical path to the hierarchy. This preserves
// explicit-root use through an equivalent bind alias and rejects unrelated
// siblings and the global hierarchy root as a delegated parent.
static inline bool selected_cgroup_hierarchy(const std::string& path, std::string& hierarchy) {
  std::ifstream mountinfo("/proc/self/mountinfo");
  for (const auto& mount : parse_cgroup_mounts(mountinfo)) {
    auto mapped = translate_cgroup_path(mount.target, mount.root, path);
    struct statx identity{};
    if (!mapped.empty() && effective_cgroup_directory(path, mount.id, identity)) {
      hierarchy = std::move(mapped);
      return true;
    }
  }
  return false;
}
} // namespace
} // namespace Workers::runtime::detail
