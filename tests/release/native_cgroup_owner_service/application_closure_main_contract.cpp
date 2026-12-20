// Separate negative-only reference executable; never installed or used by the service.
#define main secure_sandbox_application_main
#include "../../../examples/applications/secure_sandbox/main.cpp"
#undef main
#include <sstream>
#include <stdexcept>

namespace {
enum class Fault { none, deny_identity, controller_read, cleanup_read };
Fault fault = Fault::none;
unsigned injected = 0;
void require(bool ok, const char* text) { if (!ok) throw std::runtime_error(text); }
using Clock = std::chrono::steady_clock;
struct DelayOutput final : std::stringbuf {
  Clock::time_point deadline;
  explicit DelayOutput(Clock::time_point t) : deadline(t) {}
  std::streamsize xsputn(const char* s, std::streamsize n) override {
    auto count = std::stringbuf::xsputn(s, n);
    // Delay the actual success diagnostic, not the clock or kernel operation.
    std::this_thread::sleep_until(deadline + 1ms);
    return count;
  }
};
struct Redirect {
  std::ostream& out;
  std::streambuf* old;
  Redirect(std::ostream& stream, std::streambuf* buffer) : out(stream), old(stream.rdbuf(buffer)) {}
  ~Redirect() { out.rdbuf(old); }
};
constexpr std::string_view success = "distinct_cgroup=1 memory_max=67108864 pids_max=1 fork_denied=1 pids_event=1 child_reaped=1 cgroup_removed=1\n";
void clean(const std::string& before, const fs::path& path) {
  require(membership(::getpid()) == before, "membership changed");
  int status{}; errno = 0;
  require(::waitpid(-1, &status, WNOHANG) == -1 && errno == ECHILD, "child not reaped");
  require(line_at(path / "cgroup.subtree_control").empty(), "controllers not restored");
  for (const auto& entry : fs::directory_iterator(path))
    require(!entry.is_directory(), "disposable leaf contains child cgroup");
}
}
// GNU linker wrapping affects direct references in this test executable only.
// A synthetic identity can ONLY deny the operation, never authorize one.
extern "C" uid_t __real_geteuid();
extern "C" uid_t __wrap_geteuid() {
  if (fault == Fault::deny_identity) { ++injected; return 0; }
  return __real_geteuid();
}
extern "C" void __real__ZNSt14basic_ifstreamIcSt11char_traitsIcEEC1EPKcSt13_Ios_Openmode(std::ifstream*, const char*, std::ios_base::openmode);
extern "C" void __wrap__ZNSt14basic_ifstreamIcSt11char_traitsIcEEC1EPKcSt13_Ios_Openmode(std::ifstream* stream, const char* name, std::ios_base::openmode mode) {
  __real__ZNSt14basic_ifstreamIcSt11char_traitsIcEEC1EPKcSt13_Ios_Openmode(stream, name, mode);
  const std::string_view path(name);
  if (stream->is_open() && path.starts_with("/sys/fs/cgroup/") &&
      ((fault == Fault::controller_read && path.ends_with("/memory.max")) ||
       (fault == Fault::cleanup_read && path.ends_with("/cgroup.subtree_control")))) {
    ++injected;
    stream->setstate(std::ios::badbit);
  }
}
int main(int argc, char** argv) {
  try {
    require(argc == 2 || argc == 3, "expected mode [child]");
    const std::string mode(argv[1]);
    const auto before = membership(::getpid());
    require(before.has_value(), "membership absent");
    if (mode == "identity-refusal") {
      SandboxOwnerOperation op("");
      fault = Fault::deny_identity;
      const auto result = op.execute(Clock::now() + 5s);
      fault = Fault::none;
      require(injected == 1 && result.status == OwnerLaunchStatus::denied && result.error == EPERM, "identity refusal not verified");
      int status{}; errno = 0;
      require(membership(::getpid()) == before && ::waitpid(-1, &status, WNOHANG) == -1 && errno == ECHILD, "identity test changed state");
      std::cout << "PASS: negative identity observation denied (reference only)\n";
      return 0;
    }
    require(argc == 3 && __real_geteuid() != 0 && *before != "/", "normal user disposable delegated leaf required");
    const auto path = fs::path("/sys/fs/cgroup") / fs::path(*before).relative_path();
    const char* root = std::getenv("WORKERS_TEST_DELEGATED_CGROUP_ROOT");
    require(root && fs::canonical(root) == path.parent_path(), "unexpected delegated fixture");
    require(line_at(path / "cgroup.procs") == std::to_string(::getpid()), "fixture is not singleton");
    clean(*before, path);
    std::ostringstream diagnostics;
    if (mode == "controller-read" || mode == "cleanup-read") {
      std::ostringstream output;
      bool result;
      {
        Redirect err(std::cerr, diagnostics.rdbuf()), out(std::cout, output.rdbuf());
        fault = mode == "controller-read" ? Fault::controller_read : Fault::cleanup_read;
        result = limits(argv[2], true);
        fault = Fault::none;
      }
      const std::string expected = mode == "controller-read" ? "kernel controller values or event counter not verified" : "native runner cleanup not verified";
      require(!result && injected == 1 && output.str().empty() && diagnostics.str() == "Secure Sandbox: " + expected + "\n", "negative observation was not rejected");
    } else if (mode == "post-workload-deadline") {
      const auto deadline = Clock::now() + 2s;
      DelayOutput output(deadline);
      SandboxOwnerOperation op(argv[2]);
      OwnerLaunchResult result;
      {
        Redirect err(std::cerr, diagnostics.rdbuf()), out(std::cout, &output);
        result = op.execute(deadline);
      }
      require(result.status == OwnerLaunchStatus::indeterminate && result.error == ETIMEDOUT && output.str() == success && diagnostics.str().empty(), "post-workload expiration not verified");
    } else throw std::runtime_error("unknown mode");
    clean(*before, path);
    std::cout << "PASS: " << mode << " rejected or indeterminate; disposable leaf restored (reference only)\n";
    return 0;
  } catch (const std::exception& e) {
    std::cerr << "FAIL: " << e.what() << '\n'; return 1;
  }
}
