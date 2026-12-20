#include <Workers/runtime/native_cgroup_bootstrap.hpp>
#include "cgroup_mount_mapping.hpp"

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <fstream>
#include <linux/magic.h>
#include <sstream>
#include <string_view>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <unistd.h>

namespace Workers::runtime {
namespace {
// An outstanding (including unsuccessfully rolled back) transaction blocks
// another acquisition. No mutex is held across fork or process migration.
std::atomic<bool> reserved{false};
// One process-wide transaction already owns the reservation. Keep its
// creation witness here so the installed public object's layout is unchanged.
// Only the reserved owner accesses it, under the existing serialized-call
// contract. Release/acquire on reserved publishes the reset to the next owner.
struct RunnerCreation {
  struct statx identity{};
  bool recorded = false;
  bool migration_attempted = false;
} creation;


struct Fd {
  int value;
  ~Fd() { if (value >= 0) (void)::close(value); }
};

// A successful mkdir is not itself a file descriptor. Record the identity
// before attempting to open it. This relies on the documented exclusive
// management of the delegation; it does not claim atomic mkdir-and-pin.
int record_runner(int dir, const char* name, const struct statx& parent) noexcept {
  constexpr unsigned mask = STATX_TYPE | STATX_UID | STATX_INO | STATX_MNT_ID;
  struct statx identity{};
  if (::statx(dir, name, AT_SYMLINK_NOFOLLOW, mask, &identity) != 0) return errno;
  if ((identity.stx_mask & mask) != mask || !S_ISDIR(identity.stx_mode) ||
      identity.stx_uid != ::geteuid() || identity.stx_mnt_id != parent.stx_mnt_id ||
      identity.stx_dev_major != parent.stx_dev_major ||
      identity.stx_dev_minor != parent.stx_dev_minor) return ESTALE;
  creation.identity = identity;
  creation.recorded = true;
  return 0;
}

int pin_runner(int dir, const char* name, int& destination) noexcept {
  if (!creation.recorded) return ESTALE;
  Fd candidate{::openat(dir, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)};
  if (candidate.value < 0) return errno;
  if (int e = detail::verify_pinned_cgroup(candidate.value, creation.identity)) return e;
  struct stat st{};
  if (::fstat(candidate.value, &st) != 0) return errno;
  if (st.st_uid != ::geteuid()) return EPERM;
  destination = candidate.value;
  candidate.value = -1;
  return 0;
}

int read_text(int dir, const char* name, char (&buf)[4096]) noexcept {
  Fd fd{::openat(dir, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW)};
  if (fd.value < 0) return errno;
  std::size_t used = 0;
  for (;;) {
    const auto n = ::read(fd.value, buf + used, sizeof(buf) - 1 - used);
    if (n < 0 && errno == EINTR) continue;
    if (n < 0) return errno;
    if (n == 0) { buf[used] = '\0'; return 0; }
    used += static_cast<std::size_t>(n);
    if (used == sizeof(buf) - 1) return EOVERFLOW;
  }
}

int command(int dir, const char* name, const char* text) noexcept {
  Fd fd{::openat(dir, name, O_WRONLY | O_CLOEXEC | O_NOFOLLOW)};
  if (fd.value < 0) return errno;
  const auto size = std::strlen(text);
  ssize_t n;
  do { n = ::write(fd.value, text, size); } while (n < 0 && errno == EINTR);
  if (n < 0) return errno;
  // cgroup commands must be delivered in one write, never split/retried.
  return static_cast<std::size_t>(n) == size ? 0 : EIO;
}

std::string_view trim(std::string_view s) noexcept {
  const auto first = s.find_first_not_of(" \t\r\n");
  if (first == s.npos) return {};
  return s.substr(first, s.find_last_not_of(" \t\r\n") - first + 1);
}
bool token(std::string_view s, std::string_view wanted) noexcept {
  while (!(s = trim(s)).empty()) {
    const auto end = s.find_first_of(" \t\r\n");
    if (s.substr(0, end) == wanted) return true;
    if (end == s.npos) break;
    s.remove_prefix(end);
  }
  return false;
}

bool required_controllers(std::string_view text) noexcept {
  return token(text, "memory") && token(text, "pids");
}

// Root of the actual hierarchy is never a native delegation candidate.
int discover(detail::CgroupLocation& location) {
  if (int e = detail::current_cgroup_location(location)) return e;
  return location.hierarchy == "/" ? EPERM : 0;
}

// A fresh delegation may contain control files, but no other child cgroups.
// During cleanup permit only our original runner, checked by inode as well.
int children(int dir, const char* allowed, int runner_fd) noexcept {
  const int scan = ::openat(dir, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (scan < 0) return errno;
  DIR* stream = ::fdopendir(scan);
  if (!stream) { const int e = errno; (void)::close(scan); return e; }
  int result = 0;
  bool found = false;
  for (;;) {
    errno = 0;
    const auto* entry = ::readdir(stream);
    if (!entry) { result = errno; break; }
    const std::string_view name(entry->d_name);
    if (name == "." || name == "..") continue;
    struct stat st{};
    if (::fstatat(dir, entry->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0) { result = errno; break; }
    if (!S_ISDIR(st.st_mode)) continue;
    struct stat owned{};
    if (!allowed || name != allowed || runner_fd < 0 || ::fstat(runner_fd, &owned) != 0 ||
        st.st_dev != owned.st_dev || st.st_ino != owned.st_ino) { result = EBUSY; break; }
    found = true;
  }
  (void)::closedir(stream);
  return result == 0 && allowed && !found ? ESTALE : result;
}

int verify_root(int fd, const char* pid) noexcept {
  struct stat st{};
  struct statfs fs{};
  if (::fstat(fd, &st) || ::fstatfs(fd, &fs)) return errno;
  if (fs.f_type != CGROUP2_SUPER_MAGIC || st.st_uid != ::geteuid()) return EPERM;
  char text[4096];
  if (int e = read_text(fd, "cgroup.type", text)) return e;
  if (trim(text) != "domain") return ENOTSUP;
  if (int e = read_text(fd, "cgroup.controllers", text)) return e;
  if (!required_controllers(text)) return ENODEV;
  if (int e = read_text(fd, "cgroup.subtree_control", text)) return e;
  if (!trim(text).empty()) return EBUSY;
  if (int e = read_text(fd, "cgroup.procs", text)) return e;
  if (trim(text) != pid) return EBUSY;
  if (int e = children(fd, nullptr, -1)) return e;
  // Verify write access before creating anything; kernel still decides each write.
  Fd procs{::openat(fd, "cgroup.procs", O_WRONLY | O_CLOEXEC | O_NOFOLLOW)};
  if (procs.value < 0) return errno;
  Fd control{::openat(fd, "cgroup.subtree_control", O_WRONLY | O_CLOEXEC | O_NOFOLLOW)};
  return control.value < 0 ? errno : 0;
}
} // namespace

#if defined(WORKERS_ISOLATION_COVERAGE_PROBES)
// Exercise the exact production parsers using deterministic inputs. No kernel
// mutation or replacement of the actual discovery/verification path.
extern "C" __attribute__((visibility("default"))) int workers_native_cgroup_coverage_probe(
    const char* controllers, const char* membership) {
  if (!required_controllers(controllers)) return ENODEV;
  std::istringstream input(membership);
  std::string path;
  if (int e = detail::unified_membership(input, path)) return e;
  return path == "/" ? EPERM : 0;
}
extern "C" __attribute__((visibility("default"))) int workers_native_cgroup_mount_parser_coverage_probe(
    const char* text, const char* membership, const char* expected_path, unsigned expected_records) {
  std::istringstream input(text);
  const auto mounts = detail::parse_cgroup_mounts(input);
  if (mounts.size() != expected_records) return 1;
  if (mounts.empty()) return expected_path != nullptr;
  const auto path = detail::translate_cgroup_path(mounts.front().root, mounts.front().target, membership);
  if (!expected_path) return !path.empty();
  return path != expected_path ||
      detail::translate_cgroup_path(mounts.front().target, mounts.front().root, path) != membership;
}

// Synthetic mapping records are used only to drive the actual effective-mount
// checks against real directories. No filesystem mutation and no bypass of
// discovery, statx, statfs or native acquisition authorization.
extern "C" __attribute__((visibility("default"))) int workers_native_cgroup_mount_identity_coverage_probe(
    const char* foreign) {
  detail::CgroupLocation member;
  if (detail::current_cgroup_location(member)) return 1;
  Fd fd{::open(member.path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW)};
  if (fd.value < 0 || detail::verify_pinned_cgroup(fd.value, member.identity) ||
      detail::verify_pinned_cgroup(-1, member.identity) != EBADF) return 2;
  auto wrong = member.identity;
  ++wrong.stx_ino;
  if (detail::verify_pinned_cgroup(fd.value, wrong) != ESTALE) return 3;
  ++wrong.stx_mnt_id;
  if (detail::verify_pinned_cgroup(fd.value, wrong) != ESTALE) return 4;
  detail::CgroupLocation result;
  const detail::CgroupMount exact{member.identity.stx_mnt_id, member.hierarchy, member.path};
  if (detail::resolve_cgroup_membership({exact, exact}, member.hierarchy, result) ||
      !detail::same_cgroup_inode(result.identity, member.identity)) return 5;
  auto hidden = exact;
  ++hidden.id;
  if (detail::resolve_cgroup_membership({hidden}, member.hierarchy, result) != ENOTSUP ||
      detail::resolve_cgroup_membership({}, member.hierarchy, result) != ENOTSUP ||
      detail::visible_cgroup_mounts({hidden}) || detail::visible_cgroup_mounts({}) ||
      !detail::visible_cgroup_mounts({exact})) return 6;
  if (foreign) {
    // The test runner's enclosing cgroup is a different inode on the same
    // real mount. Fabricate conflicting records to prove ambiguity is refused.
    const detail::CgroupMount conflicting{member.identity.stx_mnt_id, member.hierarchy, foreign};
    if (detail::resolve_cgroup_membership({exact, conflicting}, member.hierarchy, result) != ESTALE) return 7;
  }
  return 0;
}

#endif

NativeCgroupBootstrap::~NativeCgroupBootstrap() {
  // Explicit close is the observable path. If it fails, do not release the
  // process-wide reservation or pretend the kernel state was restored.
  // In a forked child this also closes inherited FDs without moving the child.
  if (close() != 0) {
    if (runner_fd_ >= 0) (void)::close(runner_fd_);
    if (root_fd_ >= 0) (void)::close(root_fd_);
  }
}

int NativeCgroupBootstrap::acquire() {
  if (owner_ != 0) return EBUSY;
  if (::geteuid() == 0) return EPERM;
  detail::CgroupLocation location;
  if (int e = discover(location)) return e;
  auto& path = location.path;
  // All allocating operations precede the first mutation. Publish root only
  // on success via string::swap (no allocation).
  if (reserved.exchange(true, std::memory_order_acq_rel)) return EBUSY;
  owner_ = ::getpid();
  creation = {};
  cleanup_errno_ = 0;
  char pid[32];
  (void)::snprintf(pid, sizeof(pid), "%ld", static_cast<long>(owner_));
  (void)::snprintf(runner_, sizeof(runner_), "workers-native-runner-%s", pid);
  auto fail = [this](int error) { (void)close(); return error; };
  root_fd_ = ::open(path.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
  if (root_fd_ < 0) return fail(errno);
  if (int e = detail::verify_pinned_cgroup(root_fd_, location.identity)) return fail(e);
  if (int e = verify_root(root_fd_, pid)) return fail(e);
  if (::mkdirat(root_fd_, runner_, 0700) != 0) return fail(errno);
  created_ = true;
  if (int e = record_runner(root_fd_, runner_, location.identity)) return fail(e);
  if (int e = pin_runner(root_fd_, runner_, runner_fd_)) return fail(e);
  creation.migration_attempted = true;
  if (int e = command(runner_fd_, "cgroup.procs", pid)) return fail(e);
  char text[4096];
  if (int e = read_text(runner_fd_, "cgroup.procs", text)) return fail(e);
  if (trim(text) != pid) return fail(EIO);
  if (int e = read_text(root_fd_, "cgroup.procs", text)) return fail(e);
  if (!trim(text).empty()) return fail(EBUSY);
  if (int e = children(root_fd_, runner_, runner_fd_)) return fail(e);
  controller_attempt_ = true;
  if (int e = command(root_fd_, "cgroup.subtree_control", "+memory +pids")) return fail(e);
  if (int e = read_text(root_fd_, "cgroup.subtree_control", text)) return fail(e);
  if (!required_controllers(text)) return fail(EIO);
  root_.swap(path);
  return 0;
}

int NativeCgroupBootstrap::close() noexcept {
  if (owner_ == 0) return 0;
  if (owner_ != ::getpid()) return EPERM;
  root_.clear();
  cleanup_errno_ = 0;
  if (created_) {
    // Retry an interrupted pin only against the original creation witness.
    // No pathname-only removal, and no new acquisition while cleanup fails.
    if (runner_fd_ < 0) {
      if (int e = pin_runner(root_fd_, runner_, runner_fd_)) return cleanup_errno_ = e;
    }
    if (int e = children(root_fd_, runner_, runner_fd_)) return cleanup_errno_ = e;
    if (int e = children(runner_fd_, nullptr, -1)) return cleanup_errno_ = e;
    char pid[32], parent[4096], leaf[4096], enabled[4096];
    (void)::snprintf(pid, sizeof(pid), "%ld", static_cast<long>(owner_));
    if (int e = read_text(root_fd_, "cgroup.procs", parent)) return cleanup_errno_ = e;
    if (int e = read_text(runner_fd_, "cgroup.procs", leaf)) return cleanup_errno_ = e;
    const bool moved = trim(parent).empty() && trim(leaf) == pid;
    if (!moved && !(trim(parent) == pid && trim(leaf).empty())) return cleanup_errno_ = EBUSY;
    if (!creation.migration_attempted) {
      // An interrupted initial pin cannot have moved a PID or enabled any
      // controller. Refuse external changes, even on a later close retry.
      if (moved) return cleanup_errno_ = EBUSY;
      if (int e = read_text(root_fd_, "cgroup.subtree_control", enabled)) return cleanup_errno_ = e;
      if (!trim(enabled).empty()) return cleanup_errno_ = EBUSY;
      if (int e = read_text(runner_fd_, "cgroup.subtree_control", enabled)) return cleanup_errno_ = e;
      if (!trim(enabled).empty()) return cleanup_errno_ = EBUSY;
    }
    if (controller_attempt_) {
      if (int e = read_text(root_fd_, "cgroup.subtree_control", enabled)) return cleanup_errno_ = e;
      // Do not disable controllers added by another manager. The initial
      // subtree_control was empty and only these two were requested by us.
      const auto state = trim(enabled);
      if (!state.empty() && state != "memory" && state != "pids" &&
          state != "memory pids" && state != "pids memory") return cleanup_errno_ = EBUSY;
      if (!state.empty()) {
        if (int e = command(root_fd_, "cgroup.subtree_control", "-memory -pids")) return cleanup_errno_ = e;
        if (int e = read_text(root_fd_, "cgroup.subtree_control", enabled)) return cleanup_errno_ = e;
        if (!trim(enabled).empty()) return cleanup_errno_ = EIO;
      }
    }
    if (moved) {
      if (int e = command(root_fd_, "cgroup.procs", pid)) return cleanup_errno_ = e;
      if (int e = read_text(root_fd_, "cgroup.procs", parent)) return cleanup_errno_ = e;
      if (trim(parent) != pid) return cleanup_errno_ = EIO;
    }
    if (int e = read_text(runner_fd_, "cgroup.procs", leaf)) return cleanup_errno_ = e;
    if (!trim(leaf).empty()) return cleanup_errno_ = EBUSY;
    if (int e = children(root_fd_, runner_, runner_fd_)) return cleanup_errno_ = e;
    if (::unlinkat(root_fd_, runner_, AT_REMOVEDIR) != 0) return cleanup_errno_ = errno;
    created_ = false;
    controller_attempt_ = false;
  }
  if (runner_fd_ >= 0) (void)::close(runner_fd_);
  if (root_fd_ >= 0) (void)::close(root_fd_);
  runner_fd_ = root_fd_ = -1;
  owner_ = 0;
  creation = {};
  reserved.store(false, std::memory_order_release);
  return 0;
}
} // namespace Workers::runtime
