// Negative-only reference tests. No production authorization or kernel observation
// is replaced. Include the exact application source, in a separate executable.
#define main secure_sandbox_application_main
#include "../../../examples/applications/secure_sandbox/main.cpp"
#undef main
#include <sstream>
#include <streambuf>

namespace {
using Clock = std::chrono::steady_clock;
bool matches(OwnerLaunchResult result, OwnerLaunchStatus status, int error) {
  return result.status == status && result.error == error;
}
struct RejectOutput final : std::streambuf {
  bool attempted = false;
  int_type overflow(int_type) override {
    attempted = true;
    return traits_type::eof();
  }
};
// Restore the standard stream before reporting the test outcome.
struct CerrBuffer {
  std::streambuf* old;
  std::ios::iostate exceptions;
  explicit CerrBuffer(std::streambuf* buffer, std::ios::iostate mask = std::ios::goodbit)
      : old(std::cerr.rdbuf(buffer)), exceptions(std::cerr.exceptions()) {
    std::cerr.exceptions(mask);
  }
  ~CerrBuffer() {
    std::cerr.exceptions(std::ios::goodbit);
    std::cerr.rdbuf(old);
    std::cerr.exceptions(exceptions);
  }
};
}

int main(int argc, char** argv) {
  if (argc != 2) return 2;
  const std::string_view mode(argv[1]);
  // No executable exists at this path. All cases must stop before launch.
  SandboxOwnerOperation operation("");
  const auto before = membership(::getpid());
  if (!before) return 3;
  if (mode == "root-refusal") {
    if (::geteuid() != 0) return 4;
    if (!matches(operation.execute(Clock::now() + 5s), OwnerLaunchStatus::denied, EPERM)) return 5;
    std::cout << "PASS: actual root owner operation denied (reference only)\n";
  } else if (mode == "expired") {
    if (::geteuid() == 0 || ::getuid() != ::geteuid() || ::getgid() != ::getegid()) return 6;
    if (!matches(operation.execute(Clock::now() - 1s), OwnerLaunchStatus::failed, ETIMEDOUT)) return 7;
    std::cout << "PASS: expired owner operation failed before workload (reference only)\n";
  } else if (mode == "diagnostic-exception" || mode == "local-diagnostic-exception") {
    if (::geteuid() == 0 || ::getuid() != ::geteuid() || ::getgid() != ::getegid()) return 8;
    const bool local = mode == "local-diagnostic-exception";
    if (local && *before != "/") return 12;
    if (!local) {
      // Refuse to run the diagnostic test outside the two-member test fixture.
      if (*before == "/" || membership(::getppid()) != before) return 13;
      const auto path = fs::path("/sys/fs/cgroup") / fs::path(*before).relative_path();
      std::ifstream members(path / "cgroup.procs");
      int pid{}, count = 0;
      bool self = false, parent = false;
      while (members >> pid) {
        ++count;
        self = self || pid == ::getpid();
        parent = parent || pid == ::getppid();
      }
      if (!members.eof() || count != 2 || !self || !parent) return 14;
    }
    const int expected = local ? EPERM : EBUSY;
    // The parent test verifies a fresh disposable runner with two actual members.
    // Confirm real bootstrap refusal before introducing a diagnostic stream fault.
    std::ostringstream diagnostic;
    OwnerLaunchResult result{};
    {
      CerrBuffer guard(diagnostic.rdbuf());
      result = operation.execute(Clock::now() + 5s);
    }
    if (!matches(result, OwnerLaunchStatus::indeterminate, EIO) ||
        diagnostic.str() != "Secure Sandbox: native bootstrap errno=" + std::to_string(expected) + " rollback errno=0\n") return 9;
    RejectOutput rejected;
    {
      CerrBuffer guard(&rejected, std::ios::badbit);
      result = operation.execute(Clock::now() + 5s);
    }
    if (!rejected.attempted || !matches(result, OwnerLaunchStatus::indeterminate, EIO)) return 10;
    std::cout << "PASS: owner diagnostic exception contained (reference only)\n";
  } else return 2;
  int status{};
  errno = 0;
  if (::waitpid(-1, &status, WNOHANG) != -1 || errno != ECHILD || membership(::getpid()) != before) return 11;
  return 0;
}
