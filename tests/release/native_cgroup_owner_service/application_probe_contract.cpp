// Run existing observation modes against the installed public API.
// A positive result requires actual enforcement, never synthetic kernel data.
#include <Workers/runtime/linux_isolation.hpp>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {
using namespace Workers::runtime;
using namespace std::chrono_literals;
namespace fs = std::filesystem;
void require(bool condition, const char* message) {
  if (!condition) throw std::runtime_error(message);
}
std::string member() {
  std::ifstream input("/proc/self/cgroup");
  std::string line;
  while (std::getline(input, line)) if (line.starts_with("0::/")) return line.substr(3);
  throw std::runtime_error("unified membership missing");
}
void run_probe(const std::string& child, IsolationPolicy policy,
               const std::vector<std::string>& args, const char* root) {
  Supervisor supervisor;
  LinuxIsolation isolation{supervisor};
  const auto domain = supervisor.create_domain(supervisor.root(), CapabilitySet::of({Capability::create_domain}));
  require(domain.has_value() && supervisor.start_domain(*domain), "domain startup failed");
  if (root) require(isolation.set_delegated_cgroup_root(root), "authorized test root rejected");
  const auto launched = isolation.launch(*domain, policy, child, args);
  require(launched.status == LaunchStatus::enforced && launched.child_pid.has_value(), "probe enforcement absent");
  for (auto r : policy.mandatory) require(launched.enforced_restrictions.contains(r), "mandatory enforcement missing");
  const auto deadline = std::chrono::steady_clock::now() + 5s;
  bool success = false;
  while (std::chrono::steady_clock::now() < deadline) {
    siginfo_t info{};
    if (::waitid(P_PID, static_cast<id_t>(*launched.child_pid), &info, WEXITED | WNOWAIT | WNOHANG) < 0) {
      if (errno == EINTR) continue;
      throw std::runtime_error("probe observation failed");
    }
    if (info.si_pid) {
      if (info.si_code != CLD_EXITED || info.si_status != EXIT_SUCCESS)
        std::cerr << "probe exit code=" << info.si_code << " status=" << info.si_status << '\n';
      success = info.si_code == CLD_EXITED && info.si_status == EXIT_SUCCESS;
      break;
    }
    std::this_thread::sleep_for(10ms);
  }
  require(isolation.stop(*domain), "probe cleanup failed");
  require(!isolation.has_kernel_attestation(*domain), "stale attestation after cleanup");
  int status{};
  errno = 0;
  require(::waitpid(*launched.child_pid, &status, WNOHANG) == -1 && errno == ECHILD, "probe not reaped");
  require(success, "probe result rejected");
}
}
int main(int argc, char** argv) {
  try {
    require(argc == 3, "expected mode and child executable");
    const std::string mode = argv[1], child = fs::canonical(argv[2]).string();
    IsolationPolicy policy;
    policy.deny_syscall(SYS_getppid, EPERM);
    if (mode == "architecture") {
#if defined(__x86_64__)
      run_probe(child, policy, {"deny-x32"}, nullptr);
      std::cout << "PASS: existing architecture rejection probe, real seccomp and cleanup\n";
#else
      throw std::runtime_error("this coverage inventory requires x86-64");
#endif
    } else if (mode == "combined") {
      const char* root = std::getenv("WORKERS_TEST_DELEGATED_CGROUP_ROOT");
      require(root && *root && ::geteuid() != 0, "authorized disposable test scope required");
      const auto before = member();
      const auto net = fs::read_symlink("/proc/self/ns/net").string();
      constexpr auto memory_limit = 64ULL * 1024 * 1024;
      constexpr auto process_limit = 3;
      policy.deny_network_egress();
      policy.restrict_memory_bytes(memory_limit);
      policy.restrict_process_count(process_limit);
      run_probe(child, policy, {"combined-security", net, before}, root);
      require(member() == before, "requester membership changed");
      std::cout << "PASS: combined child observations, real kernel policy and cleanup\n";
    } else throw std::runtime_error("unknown probe mode");
    return EXIT_SUCCESS;
  } catch (const std::exception& e) {
    std::cerr << "FAIL: " << e.what() << '\n';
    return EXIT_FAILURE;
  }
}
