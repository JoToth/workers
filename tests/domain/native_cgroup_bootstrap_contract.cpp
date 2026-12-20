// Real kernel bootstrap/lifecycle regression. The test owns a fresh nested
// fixture; it does not bootstrap it on the production consumer's behalf.
#include <Workers/runtime/linux_isolation.hpp>
#include <Workers/runtime/native_cgroup_bootstrap.hpp>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <linux/magic.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

#if defined(WORKERS_NATIVE_CGROUP_COVERAGE_CASES)
#include "cgroup_membership_parser_cases.hpp"
#include "cgroup_mount_mapping_parser_cases.hpp"
#endif

namespace fs = std::filesystem;
using Workers::runtime::NativeCgroupBootstrap;
namespace {
int fail(const char* label) { std::cerr << "native bootstrap contract: " << label << '\n'; return 1; }
std::string member() {
  std::ifstream in("/proc/self/cgroup");
  std::string line;
  while (std::getline(in, line)) if (line.starts_with("0::/")) return "/sys/fs/cgroup" + line.substr(3);
  return {};
}
bool empty_control(const fs::path& root) {
  std::ifstream in(root / "cgroup.subtree_control");
  if (!in.is_open()) return false;
  std::string token;
  return !(in >> token) && in.eof() && !in.bad();
}
// The native bootstrap owner runs in its runner. The existing cleanup-conflict
// fixture is a real sibling, not a descendant or the immediate manager parent.
// Ownership alone must never authorize this otherwise valid cgroup directory.
bool sibling_root_refusal(Workers::runtime::LinuxIsolation& isolation,
                          const fs::path& root, const fs::path& fixture) {
  const fs::path caller = member();
  struct stat before{}, after{};
  struct statfs filesystem{};
  if (caller == fixture || caller.parent_path() != root || fixture.parent_path() != root ||
      ::stat(fixture.c_str(), &before) || before.st_uid != ::geteuid() ||
      ::statfs(fixture.c_str(), &filesystem) || filesystem.f_type != CGROUP2_SUPER_MAGIC)
    return false;
  const auto empty_members = [&fixture] {
    std::ifstream in(fixture / "cgroup.procs");
    std::string token;
    return in.is_open() && !(in >> token) && in.eof() && !in.bad();
  };
  const auto no_children = [&fixture] {
    for (const auto& entry : fs::directory_iterator(fixture))
      if (entry.is_directory()) return false;
    return true;
  };
  if (!empty_members() || !empty_control(fixture) || !no_children()) return false;
  errno = 0;
  const bool accepted = isolation.set_delegated_cgroup_root(fixture.string());
  const int error = errno;
  return !accepted && error == EPERM && member() == caller.string() &&
      ::stat(fixture.c_str(), &after) == 0 && before.st_dev == after.st_dev &&
      before.st_ino == after.st_ino && before.st_uid == after.st_uid &&
      empty_members() && empty_control(fixture) && no_children() &&
      isolation.set_delegated_cgroup_root(root.string());
}
bool restored(const fs::path& root, const fs::path& runner) {
  return member() == root.string() && empty_control(root) && !fs::exists(runner);
}
#if defined(WORKERS_NATIVE_CGROUP_COVERAGE_CASES)
int parser_contract() {
  constexpr auto valid = "1:name=/legacy\n0::/user.slice/test.scope\n";
  if (workers_native_cgroup_coverage_probe("cpu memory", valid) != ENODEV ||
      workers_native_cgroup_coverage_probe("pids memory2", valid) != ENODEV ||
      workers_native_cgroup_coverage_probe("", valid) != ENODEV ||
      workers_native_cgroup_coverage_probe("memory pids", "1:name=/legacy\n") != ENOENT ||
      workers_native_cgroup_coverage_probe("memory pids", "") != ENOENT ||
      workers_native_cgroup_coverage_probe("memory pids", "0::/\n") != EPERM ||
      workers_native_cgroup_coverage_probe("memory pids", "0::/../foreign\n") != EPERM ||
      workers_native_cgroup_coverage_probe("cpu pids memory\n", valid) != 0)
    return fail("controller/membership parser contract");
  std::cout << "native bootstrap parser faults and positive control: 8/8 PASS\n";
  return 0;
}
#endif

bool active_controls(const fs::path& root) {
  std::ifstream in(root / "cgroup.subtree_control");
  std::string line;
  return static_cast<bool>(std::getline(in, line)) &&
      (line == "memory pids" || line == "pids memory");
}

// Count actual pinned descriptors, not just the object's private state.
int pinned_fds(const fs::path& path) {
  int count = 0;
  for (const auto& entry : fs::directory_iterator("/proc/self/fd")) {
    if (fs::read_symlink(entry.path()) == path) ++count;
  }
  return count;
}

int fork_cleanup_contract(const fs::path& root) {
  auto owner = std::make_unique<NativeCgroupBootstrap>();
  if (owner->acquire()) return fail("fork cleanup acquire");
  const fs::path runner = member();
  if (runner.parent_path() != root || owner->root() != root ||
      pinned_fds(root) != 1 || pinned_fds(runner) != 1 || !active_controls(root))
    return fail("owner pinned FDs or controllers");
  const pid_t forked = ::fork();
  if (forked == 0) {
    if (owner->close() != EPERM || member() != runner ||
        pinned_fds(root) != 1 || pinned_fds(runner) != 1)
      return fail("inherited transaction close refusal");
    owner.reset(); // Actual destructor's failed-close path, no artificial FDs.
    if (member() != runner || pinned_fds(root) != 0 || pinned_fds(runner) != 0 ||
        !active_controls(root) || !fs::is_directory(runner))
      return fail("inherited destructor FD cleanup or ownership mutation");
    // Normal exit flushes instrumented shared-library coverage in the child.
    std::cout << "fork child destructor closed both pinned FDs without moving the child\n";
    return 0;
  }
  if (forked < 0) return fail("fork cleanup fork");
  int status = 0;
  pid_t waited;
  do { waited = ::waitpid(forked, &status, 0); } while (waited < 0 && errno == EINTR);
  if (waited != forked || !WIFEXITED(status) || WEXITSTATUS(status) != 0 ||
      owner->root() != root || member() != runner || pinned_fds(root) != 1 ||
      pinned_fds(runner) != 1 || !active_controls(root))
    return fail("parent ownership after fork cleanup");
  if (owner->close() || !restored(root, runner) || pinned_fds(root) != 0 || pinned_fds(runner) != 0)
    return fail("parent cleanup after fork");
  std::cout << "native bootstrap parent transaction preserved and restored\n";
  return 0;
}

int child(const fs::path& root) {
  if (member() != root || !empty_control(root)) return fail("raw scope not established");
  // Refuse to adopt a scope containing a pre-existing, unrelated child.
  const auto foreign = root / "unrelated-test-child";
  if (!fs::create_directory(foreign)) return fail("foreign fixture create");
  {
    NativeCgroupBootstrap rejected;
    if (rejected.acquire() != EBUSY || rejected.cleanup_errno() || !rejected.root().empty() ||
        member() != root || !empty_control(root) || !fs::is_directory(foreign))
      return fail("foreign child refusal");
  }
  if (!fs::remove(foreign)) return fail("foreign fixture removal");
  fs::path runner;
  {
    NativeCgroupBootstrap b, other;
    if (int e = b.acquire()) { std::cerr << "acquire errno=" << e << " rollback=" << b.cleanup_errno() << '\n'; return 1; }
    runner = member();
    if (b.root() != root || runner.parent_path() != root || runner == root ||
        b.acquire() != EBUSY || other.acquire() != EBUSY) return fail("ownership or duplicate acquisition");
    // Cleanup must not dismantle a populated/foreign subtree. Remove only
    // this fixture after observing refusal, then retry the transaction.
    if (!fs::create_directory(foreign)) return fail("cleanup conflict fixture create");
    {
      Workers::runtime::Supervisor supervisor;
      Workers::runtime::LinuxIsolation isolation(supervisor);
      if (!isolation.set_delegated_cgroup_root(root.string()) ||
          !sibling_root_refusal(isolation, root, foreign)) {
        std::error_code ec;
        (void)fs::remove(foreign, ec);
        return fail("unrelated owned sibling delegated root refusal or preservation");
      }
      std::cout << "PASS: unrelated owned sibling delegated root denied (EPERM); fixture unchanged" << std::endl;
    }
    if (b.close() != EBUSY || b.cleanup_errno() != EBUSY || member() != runner ||
        !fs::is_directory(foreign) || other.acquire() != EBUSY)
      return fail("cleanup conflict not preserved");
    if (!fs::remove(foreign) || b.close() || b.close() || b.cleanup_errno() || !restored(root, runner))
      return fail("explicit close or retry");
    // Test scope-exit cleanup after a second successful acquisition.
    if (other.acquire()) return fail("reacquisition after release");
    runner = member();
  }
  if (!restored(root, runner)) return fail("RAII cleanup");
  std::cout << "native bootstrap ownership, conflict, retry and RAII verified\n";
  return fork_cleanup_contract(root);
}
}
int main(int argc, char** argv) {
  if (argc == 3 && std::string(argv[1]) == "--child") return child(argv[2]);
  if (argc != 1) return fail("invalid invocation");
#if defined(WORKERS_NATIVE_CGROUP_COVERAGE_CASES)
  if (parser_contract() || cgroup_membership_parser_cases() || cgroup_mount_mapping_parser_cases()) return 1;
#endif
  const char* configured = std::getenv("WORKERS_TEST_DELEGATED_CGROUP_ROOT");
  if (!configured || ::geteuid() == 0) return fail("prepared normal-user test delegation required");
#if defined(WORKERS_NATIVE_CGROUP_COVERAGE_CASES)
  if (const int error = workers_native_cgroup_mount_identity_coverage_probe(configured)) {
    std::cerr << "mount identity coverage probe: " << error << '\n';
    return 1;
  }
  std::cout << "mount identity and ambiguity controls PASS\n";
#endif
  Workers::runtime::Supervisor supervisor;
  Workers::runtime::LinuxIsolation isolation(supervisor);
  if (!isolation.set_delegated_cgroup_root(configured)) return fail("invalid delegated test root");
  const auto root = fs::canonical(configured);
  const auto fixture = root / ("workers-native-contract-" + std::to_string(::getpid()));
  if (!fs::create_directory(fixture)) return fail("raw fixture already exists");
  const pid_t pid = ::fork();
  if (pid == 0) {
    // This is test-only authorization/placement. Do not write subtree_control.
    std::ofstream out(fixture / "cgroup.procs");
    if (!(out << ::getpid() << '\n')) _exit(125);
    out.close();
    if (!out) _exit(125);
    ::execl("/proc/self/exe", argv[0], "--child", fixture.c_str(), static_cast<char*>(nullptr));
    _exit(125);
  }
  int status = 0;
  pid_t waited = -1;
  if (pid > 0) do { waited = ::waitpid(pid, &status, 0); } while (waited < 0 && errno == EINTR);
  // Do not clean foreign directories on failure. The enclosing delegated
  // test scope remains responsible for any residual failed fixture.
  bool removed = false;
  for (int i = 0; i < 100; ++i) {
    std::error_code ec;
    if (fs::remove(fixture, ec)) { removed = true; break; }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  if (!removed || pid <= 0 || waited != pid || !WIFEXITED(status) || WEXITSTATUS(status))
    return fail("child or fixture cleanup failed");
  return 0;
}
