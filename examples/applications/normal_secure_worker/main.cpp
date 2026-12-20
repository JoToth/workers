// Installed public Workers API; no acquisition of external authority.
#include <Workers/runtime/linux_isolation.hpp>
#include <Workers/runtime/native_cgroup_bootstrap.hpp>
#include <cerrno>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <string_view>
#include <csignal>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
namespace {
using namespace Workers::runtime;
using namespace std::chrono_literals;
int error(const char* message, int value = 0) {
  std::cerr << "Normal Secure Worker: " << message << " (" << value << ")\n";
  return 1;
}
int run(bool limits) {
  std::error_code ec;
  const auto self = std::filesystem::canonical("/proc/self/exe", ec);
  if (ec) return error("executable identity unavailable", ec.value());
  NativeCgroupBootstrap bootstrap;
  if (limits) {
    const int status = bootstrap.acquire();
    if (status != 0) {
      std::cerr << "Normal Secure Worker: delegated startup refused; rollback errno="
                << bootstrap.cleanup_errno() << '\n';
      return error("required resource policy unavailable; no workload launched", status);
    }
  }
  bool success = false;
  {
    Supervisor supervisor;
    LinuxIsolation isolation(supervisor);
    const auto domain = supervisor.create_domain(supervisor.root(), CapabilitySet::of({Capability::create_domain}));
    if (!domain || !supervisor.start_domain(*domain)) {
      error("domain startup failed");
    } else if (limits && !isolation.set_delegated_cgroup_root(bootstrap.root())) {
      error("delegated root refused");
    } else {
      IsolationPolicy policy;
      policy.deny_syscall(SYS_getppid, EPERM);
      policy.require(IsolationRequirement::close_inherited_fds);
      if (limits) {
        policy.restrict_memory_bytes(64ULL * 1024 * 1024);
        policy.restrict_process_count(1);
      }
      const auto result = isolation.launch(*domain, policy, self.string(), {"--internal-worker"});
      if (result.status != LaunchStatus::enforced || !result.child_pid) {
        error("required workload policy not enforced", LinuxIsolation::last_kernel_setup_errno());
      } else {
        const int pid = *result.child_pid;
        const auto observe = [pid](int flags, int code, int value) {
          const auto deadline = std::chrono::steady_clock::now() + 5s;
          while (std::chrono::steady_clock::now() < deadline) {
            siginfo_t info{};
            if (::waitid(P_PID, static_cast<id_t>(pid), &info, flags | WNOHANG) != 0) {
              if (errno == EINTR) continue;
              return false;
            }
            if (info.si_pid == pid) return info.si_code == code && info.si_status == value;
            std::this_thread::sleep_for(10ms);
          }
          return false;
        };
        const bool verified = observe(WSTOPPED | WEXITED | WNOWAIT, CLD_STOPPED, SIGSTOP) &&
            result.enforced_restrictions == policy.mandatory && isolation.has_kernel_attestation(*domain);
        const bool exited = verified && ::kill(pid, SIGCONT) == 0 &&
            observe(WEXITED | WNOWAIT, CLD_EXITED, 0);
        const bool stopped = isolation.stop(*domain);
        int status{};
        errno = 0;
        const bool reaped = ::waitpid(pid, &status, WNOHANG) == -1 && errno == ECHILD;
        success = verified && exited && stopped && reaped && !isolation.has_kernel_attestation(*domain);
        if (!success) error("workload observation or cleanup failed");
      }
    }
  }
  if (limits) {
    const int status = bootstrap.close();
    if (status != 0) return error("delegated startup cleanup failed", status);
  }
  if (!success) return 1;
  std::cout << "policy=" << (limits ? "resource-and-seccomp" : "seccomp-only")
            << " seccomp_denied=1 child_reaped=1\n";
  return 0;
}
}
int main(int argc, char** argv) {
  // The internal child is a harmless observation, not an authorization endpoint.
  if (argc == 2 && std::string_view(argv[1]) == "--internal-worker") {
    errno = 0;
    if (::syscall(SYS_getppid) != -1 || errno != EPERM) return 1;
    return ::raise(SIGSTOP) == 0 ? 0 : 1;
  }
  if (argc == 1) return run(true);
  if (argc == 2 && std::string_view(argv[1]) == "--seccomp-only") return run(false);
  std::cerr << "Usage: normal_secure_worker [--seccomp-only]\n";
  return 2;
}
