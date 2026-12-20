// Test-only negative observations. Never supply successful policy or authority.
#define main example_main
#include "../../../examples/applications/normal_secure_worker/main.cpp"
#undef main
#include <cstdlib>
#include <cstring>
namespace {
using namespace Workers::runtime;
std::string_view mode;
int calls = 0;
}
extern "C" bool real_start(Supervisor*, DomainHandle)
    asm("__real__ZN7Workers7runtime10Supervisor12start_domainENS0_12DomainHandleE");
extern "C" bool wrap_start(Supervisor*, DomainHandle)
    asm("__wrap__ZN7Workers7runtime10Supervisor12start_domainENS0_12DomainHandleE");
bool wrap_start(Supervisor* s, DomainHandle d) {
  if (mode == "domain") { ++calls; return false; }
  return real_start(s, d);
}
extern "C" bool real_root(LinuxIsolation*, std::string)
    asm("__real__ZN7Workers7runtime14LinuxIsolation25set_delegated_cgroup_rootENSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEE");
extern "C" bool wrap_root(LinuxIsolation*, std::string)
    asm("__wrap__ZN7Workers7runtime14LinuxIsolation25set_delegated_cgroup_rootENSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEE");
bool wrap_root(LinuxIsolation* s, std::string root) {
  if (mode == "root") { ++calls; return false; }
  return real_root(s, std::move(root));
}
extern "C" LaunchResult real_launch(LinuxIsolation*, DomainHandle, const IsolationPolicy&, const std::string&, const std::vector<std::string>&)
    asm("__real__ZN7Workers7runtime14LinuxIsolation6launchENS0_12DomainHandleERKNS0_15IsolationPolicyERKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEERKSt6vectorISB_SaISB_EE");
extern "C" LaunchResult wrap_launch(LinuxIsolation*, DomainHandle, const IsolationPolicy&, const std::string&, const std::vector<std::string>&)
    asm("__wrap__ZN7Workers7runtime14LinuxIsolation6launchENS0_12DomainHandleERKNS0_15IsolationPolicyERKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEERKSt6vectorISB_SaISB_EE");
LaunchResult wrap_launch(LinuxIsolation* s, DomainHandle d, const IsolationPolicy& p, const std::string& path, const std::vector<std::string>& args) {
  if (mode == "launch") { ++calls; return {LaunchStatus::denied, std::nullopt, {}}; }
  return real_launch(s, d, p, path, args);
}
extern "C" int __real_waitid(idtype_t, id_t, siginfo_t*, int);
extern "C" int __wrap_waitid(idtype_t type, id_t id, siginfo_t* info, int flags) {
  if (mode == "interrupt" && calls == 0) { ++calls; errno = EINTR; return -1; }
  const int result = __real_waitid(type, id, info, flags);
  // The actual child is not reaped by WNOWAIT. Withhold an observation only
  // in this reference process to exercise the real timeout and cleanup path.
  if (mode == "timeout" && result == 0 && (flags & WNOWAIT)) {
    ++calls;
    *info = siginfo_t{};
  }
  return result;
}
int main(int argc, char** argv) {
  if (argc == 2 && std::string_view(argv[1]) == "--internal-worker") return example_main(argc, argv);
  if (argc != 2) return 90;
  mode = argv[1];
  if (mode != "domain" && mode != "root" && mode != "launch" && mode != "interrupt" && mode != "timeout") return 91;
  char option[] = "--seccomp-only";
  char* args[] = {argv[0], option, nullptr};
  const int result = example_main(mode == "root" ? 1 : 2, args);
  int status{};
  errno = 0;
  if (::waitpid(-1, &status, WNOHANG) != -1 || errno != ECHILD) return 92;
  if (calls == 0 || (mode != "timeout" && calls != 1)) return 93;
  if (result != (mode == "interrupt" ? 0 : 1)) return 94;
  std::cerr << "REFERENCE CONTROL: " << mode << "; no remaining children\n";
  return 0;
}
