// v0.6.0-preview.5 — real-child private-root / mount confinement RED.
// The preview.4 masked-path mechanism is not a private root. These contracts
// demand positive child-observed evidence, and never treat unsupported as PASS.
#include <catch2/catch_test_macros.hpp>
#include <Workers/runtime/linux_isolation.hpp>
#include <Workers/runtime/domain_capabilities.hpp>
#include <Workers/runtime/supervisor.hpp>

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <optional>
#include <signal.h>
#include <string>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

#ifndef KERNEL_PROBE_CHILD_PATH
#error "KERNEL_PROBE_CHILD_PATH must resolve to actual probe child"
#endif

namespace {
using namespace Workers::runtime;
using namespace std::chrono_literals;

DomainHandle running_domain(Supervisor& s) {
  const auto d = s.create_domain(s.root(), CapabilitySet::of({Capability::create_domain}));
  REQUIRE(d.has_value());
  REQUIRE(s.start_domain(*d));
  return *d;
}

struct ScopedFixture {
  std::filesystem::path root;
  ScopedFixture() {
    char pattern[] = "/tmp/workers-private-root-red-XXXXXX";
    char* const result = ::mkdtemp(pattern);
    REQUIRE(result != nullptr);
    root = result;
    std::ofstream(root / "secret.txt") << "PRIVATE-ROOT-HOST-SENTINEL";
    REQUIRE(std::filesystem::exists(root / "secret.txt"));
  }
  ~ScopedFixture() { std::error_code ignored; std::filesystem::remove_all(root, ignored); }
  ScopedFixture(const ScopedFixture&) = delete;
  ScopedFixture& operator=(const ScopedFixture&) = delete;
};

struct ChildReaper {
  std::optional<pid_t> pid;
  explicit ChildReaper(std::optional<int> value) : pid(value) {}
  ~ChildReaper() {
    if (!pid) return;
    (void)::kill(*pid, SIGKILL);
    int status = 0;
    while (::waitpid(*pid, &status, 0) == -1 && errno == EINTR) {}
  }
  bool success() {
    if (!pid) return false;
    for (int i = 0; i < 250; ++i) {
      int status = 0;
      const auto waited = ::waitpid(*pid, &status, WNOHANG);
      if (waited == *pid) {
        pid.reset();
        return WIFEXITED(status) && WEXITSTATUS(status) == 0;
      }
      if (waited < 0 && errno != EINTR) return false;
      std::this_thread::sleep_for(10ms);
    }
    return false;
  }
};

IsolationPolicy mount_policy() {
  IsolationPolicy p;
  p.enable_private_root();
  p.require(IsolationRequirement::close_inherited_fds);
  return p;
}

void expect_child_private(LinuxIsolation& isolation, DomainHandle domain,
                          const IsolationPolicy& policy, const std::string& mode,
                          const std::vector<std::string>& args = {}) {
  std::vector<std::string> arguments{mode};
  arguments.insert(arguments.end(), args.begin(), args.end());
  const auto result = isolation.launch(domain, policy, KERNEL_PROBE_CHILD_PATH, arguments);
  ChildReaper child{result.child_pid};
  INFO("A real child with a genuinely private root is REQUIRED; unsupported is not a pass");
  REQUIRE(result.status == LaunchStatus::enforced);
  REQUIRE(result.child_pid.has_value());
  REQUIRE(result.enforced_restrictions.contains(IsolationRequirement::mount_namespace));
  REQUIRE(child.success()); // actual child's exit status, NOT parent's metadata
}

template<class Policy>
bool configure_private_root(Policy& p, const std::string& root) {
  if constexpr (requires(Policy& value, std::string path) { value.set_private_root(path); }) {
    p.set_private_root(root);
    return true;
  } else if constexpr (requires(Policy& value, std::string path) { value.use_private_root(path); }) {
    p.use_private_root(root);
    return true;
  }
  (void)p; (void)root;
  return false;
}

struct RedirectStdin {
  int saved = -1;
  explicit RedirectStdin(const char* path) {
    saved = ::dup(STDIN_FILENO);
    REQUIRE(saved >= 0);
    const int source = ::open(path, O_RDONLY | O_CLOEXEC);
    REQUIRE(source >= 0);
    REQUIRE(::dup2(source, STDIN_FILENO) == STDIN_FILENO);
    ::close(source);
  }
  ~RedirectStdin() { if (saved >= 0) { (void)::dup2(saved, STDIN_FILENO); ::close(saved); } }
  RedirectStdin(const RedirectStdin&) = delete;
  RedirectStdin& operator=(const RedirectStdin&) = delete;
};

struct RestoreCwd {
  int fd = -1;
  explicit RestoreCwd(const std::filesystem::path& root) {
    fd = ::open(".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    REQUIRE(fd >= 0);
    REQUIRE(::chdir(root.c_str()) == 0);
  }
  ~RestoreCwd() { if (fd >= 0) { (void)::fchdir(fd); ::close(fd); } }
};
}  // namespace

TEST_CASE("ROOT-01 private filesystem root is explicitly requestable", "[private-root][red]") {
  IsolationPolicy p;
  // A mount namespace alone is not a private root; this API must express one.
  REQUIRE(configure_private_root(p, "/nonexistent/workers-private-root"));
}

TEST_CASE("ROOT-02 executing child sees a root inode distinct from host", "[private-root][red]") {
  struct stat host{};
  REQUIRE(::stat("/", &host) == 0);
  Supervisor s; LinuxIsolation isolation{s}; const auto d = running_domain(s);
  expect_child_private(isolation, d, mount_policy(), "private-root-different",
      {std::to_string(static_cast<unsigned long long>(host.st_dev)),
       std::to_string(static_cast<unsigned long long>(host.st_ino))});
}

TEST_CASE("ROOT-03 private root blocks an unapproved absolute host fixture", "[private-root][red]") {
  ScopedFixture fixture;
  REQUIRE(::access((fixture.root / "secret.txt").c_str(), R_OK) == 0);
  Supervisor s; LinuxIsolation isolation{s}; const auto d = running_domain(s);
  expect_child_private(isolation, d, mount_policy(), "private-root-invisible",
      {(fixture.root / "secret.txt").string()});
}

TEST_CASE("ROOT-04 inherited host working directory cannot leak relative paths", "[private-root][red]") {
  ScopedFixture fixture;
  RestoreCwd cwd{fixture.root};
  Supervisor s; LinuxIsolation isolation{s}; const auto d = running_domain(s);
  expect_child_private(isolation, d, mount_policy(), "private-root-relative", {"secret.txt"});
}

TEST_CASE("ROOT-05 lexical dot-dot traversal cannot reach a host fixture", "[private-root][red]") {
  ScopedFixture fixture;
  const std::string traversal = "/../../.." + (fixture.root / "secret.txt").string();
  REQUIRE(::access(traversal.c_str(), R_OK) == 0); // precondition
  Supervisor s; LinuxIsolation isolation{s}; const auto d = running_domain(s);
  expect_child_private(isolation, d, mount_policy(), "private-root-invisible", {traversal});
}

TEST_CASE("ROOT-06 symlink alias cannot bypass the private-root boundary", "[private-root][red]") {
  ScopedFixture fixture;
  const auto alias = fixture.root / "alias";
  REQUIRE(::symlink((fixture.root / "secret.txt").c_str(), alias.c_str()) == 0);
  REQUIRE(::access(alias.c_str(), R_OK) == 0); // host baseline
  Supervisor s; LinuxIsolation isolation{s}; const auto d = running_domain(s);
  expect_child_private(isolation, d, mount_policy(), "private-root-invisible", {alias.string()});
}

TEST_CASE("ROOT-07 proc self root alias cannot resolve the host fixture", "[private-root][red]") {
  ScopedFixture fixture;
  REQUIRE(::access(("/proc/self/root" + (fixture.root / "secret.txt").string()).c_str(), R_OK) == 0);
  Supervisor s; LinuxIsolation isolation{s}; const auto d = running_domain(s);
  expect_child_private(isolation, d, mount_policy(), "private-root-proc-alias",
      {(fixture.root / "secret.txt").string()});
}

TEST_CASE("ROOT-08 inherited standard descriptor cannot read a host secret", "[private-root][red]") {
  ScopedFixture fixture;
  RedirectStdin stdin_guard{(fixture.root / "secret.txt").c_str()};
  Supervisor s; LinuxIsolation isolation{s}; const auto d = running_domain(s);
  expect_child_private(isolation, d, mount_policy(), "private-root-fd-zero");
}

TEST_CASE("ROOT-09 private-root child writes cannot appear on host filesystem", "[private-root][red]") {
  ScopedFixture fixture;
  const auto output = fixture.root / "child-output";
  REQUIRE_FALSE(std::filesystem::exists(output));
  Supervisor s; LinuxIsolation isolation{s}; const auto d = running_domain(s);
  expect_child_private(isolation, d, mount_policy(), "private-root-write", {output.string()});
  REQUIRE_FALSE(std::filesystem::exists(output));
}

TEST_CASE("ROOT-10 child starts with a neutral private working directory", "[private-root][red]") {
  ScopedFixture fixture;
  RestoreCwd cwd{fixture.root};
  Supervisor s; LinuxIsolation isolation{s}; const auto d = running_domain(s);
  expect_child_private(isolation, d, mount_policy(), "private-root-cwd");
}

TEST_CASE("ROOT-CTRL existing selected host-path mask still enforces denial", "[private-root][control]") {
  REQUIRE(::access("/etc/passwd", R_OK) == 0);
  Supervisor s; LinuxIsolation isolation{s}; const auto d = running_domain(s);
  IsolationPolicy policy;
  policy.forbid_host_path("/etc/passwd");
  expect_child_private(isolation, d, policy, "forbidden-file", {"/etc/passwd"});
}

TEST_CASE("ROOT-11 each private-root setup failure rolls back without an attested child",
          "[private-root][fault]") {
  // The named failure points span inherited stdio sanitation, mount setup,
  // pivot_root, old-root detach, proc mount and the post-pivot exec boundary.
  // These are real forked children; fault injection only changes the syscall
  // outcome at one selected setup stage, never the no-spawn contract.
  for (std::size_t stage = 10; stage <= 21; ++stage) {
    Supervisor s;
    LinuxIsolation isolation{s};
    const auto d = running_domain(s);
    isolation.fail_next_setup_after(stage);
    const auto result = isolation.launch(d, mount_policy(), KERNEL_PROBE_CHILD_PATH,
                                         {"private-root-cwd"});
    INFO("private-root fault stage " + std::to_string(stage));
    REQUIRE(result.status != LaunchStatus::enforced);
    REQUIRE_FALSE(result.child_pid.has_value());
    REQUIRE_FALSE(isolation.has_kernel_attestation(d));
    REQUIRE_FALSE(isolation.stop(d));
  }
}

TEST_CASE("ROOT-12 a custom root image cannot silently fall back to host root",
          "[private-root][fault]") {
  Supervisor s;
  LinuxIsolation isolation{s};
  const auto d = running_domain(s);
  IsolationPolicy policy;
  policy.set_private_root("/nonexistent/workers-private-root");
  const auto result = isolation.launch(d, policy, KERNEL_PROBE_CHILD_PATH,
                                       {"private-root-cwd"});
  REQUIRE(result.status == LaunchStatus::unsupported);
  REQUIRE_FALSE(result.child_pid.has_value());
  REQUIRE_FALSE(isolation.has_kernel_attestation(d));
}

TEST_CASE("ROOT-13 explicit private-root setup error preserves kernel diagnostic",
          "[private-root][fault]") {
  Supervisor s;
  LinuxIsolation isolation{s};
  const auto d = running_domain(s);
  isolation.fail_next_setup_after(20); // after pivot; no /proc fallback
  const auto result = isolation.launch(d, mount_policy(), KERNEL_PROBE_CHILD_PATH,
                                       {"private-root-cwd"});
  REQUIRE(result.status == LaunchStatus::setup_failed);
  REQUIRE_FALSE(result.child_pid.has_value());
  REQUIRE(LinuxIsolation::last_kernel_setup_errno() == EIO);
  REQUIRE_FALSE(isolation.has_kernel_attestation(d));
}

TEST_CASE("ROOT-14 legacy mount namespace retains filesystem without private-root opt-in",
          "[private-root][regression]") {
  Supervisor s;
  LinuxIsolation isolation{s};
  const auto d = running_domain(s);
  IsolationPolicy policy;
  policy.require(IsolationRequirement::mount_namespace);
  // Legacy namespace-only execution must not be forced through a new /proc mount.
  const auto result = isolation.launch(d, policy, KERNEL_PROBE_CHILD_PATH,
                                       {"forbidden-file", "/definitely/no-such-host-file"});
  ChildReaper child{result.child_pid};
  REQUIRE(result.status == LaunchStatus::enforced);
  REQUIRE(result.child_pid.has_value());
  REQUIRE(LinuxIsolation::last_kernel_setup_errno() == 0);
  REQUIRE(child.success());
}

#if defined(WORKERS_GCOV_CHILD_FLUSH)
TEST_CASE("ROOT-15 gcov environment setup failures cleanly roll back", "[private-root][coverage]") {
  for (std::size_t stage : {22u, 23u}) {
    Supervisor supervisor;
    LinuxIsolation isolation{supervisor};
    const auto domain = running_domain(supervisor);
    isolation.fail_next_setup_after(stage);
    const auto result = isolation.launch(domain, mount_policy(), KERNEL_PROBE_CHILD_PATH,
                                         {"private-root-cwd"});
    INFO("gcov environment failure stage " + std::to_string(stage));
    REQUIRE(result.status == LaunchStatus::setup_failed);
    REQUIRE_FALSE(result.child_pid.has_value());
    REQUIRE_FALSE(isolation.has_kernel_attestation(domain));
  }
}
#endif

TEST_CASE("ROOT-16 invalid private-root executable fails after attempted execveat", "[private-root][fault]") {
  char path[] = "/tmp/workers-private-root-invalid-exec-XXXXXX";
  const int fd = ::mkstemp(path);
  REQUIRE(fd >= 0);
  struct RemoveFile {
    std::string path;
    ~RemoveFile() { (void)::unlink(path.c_str()); }
  } cleanup{path};
  constexpr char invalid_image[] = "not an ELF image\n";
  REQUIRE(::write(fd, invalid_image, sizeof(invalid_image) - 1) ==
          static_cast<ssize_t>(sizeof(invalid_image) - 1));
  REQUIRE(::fchmod(fd, 0700) == 0);
  REQUIRE(::close(fd) == 0);
  Supervisor supervisor;
  LinuxIsolation isolation{supervisor};
  const auto domain = running_domain(supervisor);
  const auto result = isolation.launch(domain, mount_policy(), path, {});
  REQUIRE(result.status == LaunchStatus::setup_failed);
  REQUIRE_FALSE(result.child_pid.has_value());
  REQUIRE_FALSE(isolation.has_kernel_attestation(domain));
}


TEST_CASE("ROOT-17 coverage observes pre-exec cleanup and actual failed exec branches",
          "[private-root][coverage]") {
  char path[] = "/tmp/workers-private-root-tail-coverage-XXXXXX";
  const int fd = ::mkstemp(path);
  REQUIRE(fd >= 0);
  struct RemoveFile {
    std::string path;
    ~RemoveFile() { (void)::unlink(path.c_str()); }
  } cleanup{path};
  constexpr char invalid_image[] = "intentionally invalid executable\n";
  REQUIRE(::write(fd, invalid_image, sizeof(invalid_image) - 1) ==
          static_cast<ssize_t>(sizeof(invalid_image) - 1));
  REQUIRE(::fchmod(fd, 0700) == 0);
  REQUIRE(::close(fd) == 0);

  Supervisor supervisor;
  LinuxIsolation isolation{supervisor};
  const auto domain = running_domain(supervisor);
  for (const bool private_root : {false, true}) {
    IsolationPolicy policy;
    if (private_root) policy.enable_private_root();
    else policy.require(IsolationRequirement::mount_namespace);
    isolation.fail_next_setup_after(25); // real exec failure, gcov only at failure
    const auto result = isolation.launch(domain, policy, path, {});
    INFO("actual failed exec, private_root=" + std::to_string(private_root));
    REQUIRE(result.status == LaunchStatus::setup_failed);
    REQUIRE_FALSE(result.child_pid.has_value());
    REQUIRE_FALSE(isolation.has_kernel_attestation(domain));
    REQUIRE(LinuxIsolation::last_kernel_setup_errno() == ENOEXEC);
  }

#if defined(WORKERS_ENABLE_COVERAGE) || defined(WORKERS_GCOV_CHILD_FLUSH)
  isolation.fail_next_setup_after(24); // real pivot then pre-dump cwd restore
  const auto result = isolation.launch(domain, mount_policy(), KERNEL_PROBE_CHILD_PATH,
                                       {"private-root-cwd"});
  REQUIRE(result.status == LaunchStatus::setup_failed);
  REQUIRE_FALSE(result.child_pid.has_value());
  REQUIRE_FALSE(isolation.has_kernel_attestation(domain));
  REQUIRE(LinuxIsolation::last_kernel_setup_errno() == EIO);
#endif
}
