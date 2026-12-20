// Execute a negative membership observation under actual library seccomp.
// The namespace comparator input is synthetic; this is not network evidence.
#include <Workers/runtime/linux_isolation.hpp>
#include <cerrno>
#include <chrono>
#include <iostream>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
using namespace Workers::runtime;
using namespace std::chrono_literals;
int main(int argc, char** argv) {
  if (argc != 2) return 2;
  Supervisor supervisor;
  LinuxIsolation isolation{supervisor};
  const auto domain = supervisor.create_domain(supervisor.root(), CapabilitySet::of({Capability::create_domain}));
  if (!domain || !supervisor.start_domain(*domain)) return 3;
  IsolationPolicy policy;
  policy.deny_syscall(SYS_getppid, EPERM);
  const auto launched = isolation.launch(*domain, policy, argv[1], {"combined-security", "reference-not-a-namespace", "reference-not-a-membership"});
  if (launched.status != LaunchStatus::enforced || !launched.child_pid) return 4;
  bool observed = false;
  const auto deadline = std::chrono::steady_clock::now() + 5s;
  while (std::chrono::steady_clock::now() < deadline) {
    siginfo_t info{};
    if (::waitid(P_PID, *launched.child_pid, &info, WEXITED | WNOWAIT | WNOHANG) < 0) {
      if (errno == EINTR) continue;
      break;
    }
    if (info.si_pid) { observed = info.si_code == CLD_EXITED && info.si_status == 84; break; }
    std::this_thread::sleep_for(10ms);
  }
  if (!isolation.stop(*domain) || isolation.has_kernel_attestation(*domain)) return 5;
  int status{}; errno = 0;
  if (::waitpid(*launched.child_pid, &status, WNOHANG) != -1 || errno != ECHILD || !observed) return 6;
  std::cout << "PASS: missing child membership rejected; child reaped (reference only)\n";
}
