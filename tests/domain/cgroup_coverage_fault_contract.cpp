// Deterministic filesystem/cgroup fault-path contracts (no kernel delegation).
#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <unistd.h>

extern "C" int workers_isolation_coverage_probe(int scenario, const char* directory);
namespace fs = std::filesystem;

int main() {
  const auto base = fs::temp_directory_path() /
      ("workers-cgroup-coverage-" + std::to_string(::getpid()));
  fs::create_directory(base);
  struct Cleanup { fs::path path; ~Cleanup() { std::error_code ec; fs::remove_all(path, ec); } } cleanup{base};
  auto write = [&](const char* file, const std::string& data) {
    std::ofstream out(base / file, std::ios::trunc);
    if (!out || !(out << data)) std::abort();
  };
  auto erase = [&](const char* name) { fs::remove(base / name); };
  auto fail = [&](int scenario, const char* label) {
    const int result = workers_isolation_coverage_probe(scenario, base.c_str());
    if (result != 0) { std::cerr << "FAIL " << label << ": " << result << '\n'; std::abort(); }
  };

  // Missing controller file, missing mandatory controller.
  fail(1, "missing controller files");
  write("cgroup.controllers", "cpu memory\n");
  write("cgroup.subtree_control", "\n");
  fail(2, "pids controller unavailable");

  // Missing membership file after readable controller declarations.
  write("cgroup.controllers", "memory pids\n");
  fail(3, "missing member list");

  // A populated internal cgroup cannot enable domain controllers.
  write("cgroup.procs", "123\n");
  fail(4, "populated internal cgroup");

  // Simulate post-write read failure, then a write accepted without controller
  // activation: both must fail closed, independent of Linux cgroup delegation.
  write("cgroup.procs", "\n");
  fail(5, "subtree post-write read failure");
  fail(6, "subtree control readback mismatch");

  fail(7, "unsafe /proc/self/cgroup membership");
  fail(8, "no unified hierarchy membership");
  erase("cgroup.procs");
  fail(9, "cannot assign child to missing cgroup.procs");

  write("cgroup.procs", "99999999\n");
  fail(11, "kernel membership readback excludes child");
  erase("cgroup.controllers");
  fail(12, "delegation controllers file is absent");

  fail(13, "missing /proc/self/cgroup membership fails closed");
  if (workers_isolation_coverage_probe(999, base.c_str()) != -1) std::abort();

  // Nonempty directory drives bounded ENOTEMPTY retries; it must never be
  // treated as successfully removed.
  fail(10, "nonempty cgroup cleanup");
  std::cout << "14 cgroup fault paths fail closed\n";
}
