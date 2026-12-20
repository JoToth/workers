#include "faults.hpp"
#include <cerrno>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <fcntl.h>
#include <stdexcept>
#include <sys/stat.h>
#include <unistd.h>

namespace {
using faults::Point;
struct Plan {
  bool armed = false;
  bool enabled = false;
  Point first = Point::none, second = Point::none;
  int first_error = 0, second_error = 0;
  unsigned first_hits = 0, second_hits = 0;
  struct stat root{};
  char runner_name[256]{}, runner_procs[4096]{}, root_procs[4096]{}, root_control[4096]{};
} plan;

template<class T> T real(const char* name) noexcept {
  auto symbol = ::dlsym(RTLD_NEXT, name);
  if (!symbol) ::_exit(125);
  return reinterpret_cast<T>(symbol);
}
bool root_dir(int fd) noexcept {
  struct stat st{};
  return ::fstat(fd, &st) == 0 && st.st_dev == plan.root.st_dev && st.st_ino == plan.root.st_ino;
}
bool fd_path(int fd, const char* wanted) noexcept {
  char proc[64], path[4096];
  const int len = std::snprintf(proc, sizeof(proc), "/proc/self/fd/%d", fd);
  if (len <= 0 || static_cast<std::size_t>(len) >= sizeof(proc)) return false;
  const auto n = ::readlink(proc, path, sizeof(path)-1);
  if (n < 0 || static_cast<std::size_t>(n) >= sizeof(path)-1) return false;
  path[n] = '\0';
  return std::strcmp(path, wanted) == 0;
}
bool data_is(const void* data, std::size_t n, const char* text) noexcept {
  return n == std::strlen(text) && std::memcmp(data, text, n) == 0;
}
int inject(Point point) noexcept {
  if (point == Point::none) return 0;
  if (plan.first == point && plan.first_hits == 0) {
    ++plan.first_hits;
    return plan.first_error;
  }
  if (plan.second == point && plan.first_hits == 1 && plan.second_hits == 0) {
    ++plan.second_hits;
    return plan.second_error;
  }
  return 0;
}
void copy_path(char* dest, std::size_t n, const std::filesystem::path& path) {
  if (path.native().size() >= n) throw std::runtime_error("fault path exceeds bound");
  std::memcpy(dest, path.c_str(), path.native().size()+1);
}
}

namespace faults {
void arm(const std::filesystem::path& root, const std::filesystem::path& runner,
         Point first, int first_error, Point second, int second_error) {
  if (plan.armed || runner.parent_path() != root || first == Point::none || first_error <= 0 ||
      (second != Point::none && second_error <= 0))
    throw std::runtime_error("invalid fault plan");
  plan = {};
  if (::stat(root.c_str(), &plan.root) || !S_ISDIR(plan.root.st_mode) || plan.root.st_uid != ::geteuid())
    throw std::runtime_error("fault root identity");
  copy_path(plan.runner_name, sizeof(plan.runner_name), runner.filename());
  copy_path(plan.runner_procs, sizeof(plan.runner_procs), runner / "cgroup.procs");
  copy_path(plan.root_procs, sizeof(plan.root_procs), root / "cgroup.procs");
  copy_path(plan.root_control, sizeof(plan.root_control), root / "cgroup.subtree_control");
  plan.first = first; plan.second = second;
  plan.first_error = first_error; plan.second_error = second_error;
  plan.armed = true;
}
Hits disarm() noexcept {
  plan.armed = false;
  return {plan.first_hits, plan.second_hits, plan.enabled};
}
}

extern "C" int openat(int fd, const char* name, int flags, ...) {
  using Fn = int(*)(int, const char*, int, ...);
  static const auto call = real<Fn>("openat");
  const int saved = errno;
  if (plan.armed && root_dir(fd)) {
    Point point = Point::none;
    if ((flags & O_DIRECTORY) && std::strcmp(name, plan.runner_name) == 0)
      point = Point::pin_runner;
    else if (plan.enabled && (flags & O_ACCMODE) == O_RDONLY && std::strcmp(name, "cgroup.subtree_control") == 0)
      point = Point::enable_readback;
    if (const int error = inject(point)) { errno = error; return -1; }
  }
  errno = saved;
  if ((flags & O_CREAT) || (flags & O_TMPFILE) == O_TMPFILE) {
    va_list args; va_start(args, flags);
    const auto mode = va_arg(args, mode_t); va_end(args);
    return call(fd, name, flags, mode);
  }
  return call(fd, name, flags);
}

extern "C" ssize_t write(int fd, const void* data, std::size_t n) {
  using Fn = ssize_t(*)(int, const void*, std::size_t);
  static const auto call = real<Fn>("write");
  const int saved = errno;
  Point point = Point::none;
  if (plan.armed) {
    if (fd_path(fd, plan.root_control)) {
      if (data_is(data, n, "+memory +pids")) point = Point::enable;
      if (data_is(data, n, "-memory -pids")) point = Point::disable;
    } else {
      char pid[32]; std::snprintf(pid, sizeof(pid), "%ld", static_cast<long>(::getpid()));
      if (data_is(data, n, pid)) {
        if (fd_path(fd, plan.runner_procs)) point = Point::migrate;
        if (fd_path(fd, plan.root_procs)) point = Point::restore;
      }
    }
    if (const int error = inject(point)) { errno = error; return -1; }
  }
  errno = saved;
  const auto result = call(fd, data, n);
  if (plan.armed && point == Point::enable && result == static_cast<ssize_t>(n)) plan.enabled = true;
  return result;
}

extern "C" int unlinkat(int fd, const char* name, int flags) noexcept {
  using Fn = int(*)(int, const char*, int);
  static const auto call = real<Fn>("unlinkat");
  const int saved = errno;
  if (plan.armed && flags == AT_REMOVEDIR && root_dir(fd) && std::strcmp(name, plan.runner_name) == 0) {
    if (const int error = inject(Point::remove)) { errno = error; return -1; }
  }
  errno = saved;
  return call(fd, name, flags);
}
