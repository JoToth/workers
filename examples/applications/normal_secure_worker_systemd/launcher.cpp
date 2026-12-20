// Optional ordinary-user deployment launcher. It is not a policy authority.
#include <cerrno>
#include <filesystem>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>
#include <unistd.h>

namespace {
int fail(const char* message, int value) {
  std::cerr << "Normal Secure Worker startup: " << message << " (" << value << ")\n";
  return 1;
}
}

int main(int argc, char** argv) {
  const bool seccomp = argc == 2 && std::string_view(argv[1]) == "--seccomp-only";
  if (argc != 1 && !seccomp) {
    std::cerr << "Usage: normal_secure_worker [--seccomp-only]\n";
    return 2;
  }
  if (::getuid() == 0 || ::geteuid() == 0 || ::getuid() != ::geteuid() ||
      ::getgid() != ::getegid()) return fail("ordinary user required", EPERM);
  std::error_code ec;
  const auto self = std::filesystem::canonical("/proc/self/exe", ec);
  if (ec) return fail("executable identity unavailable", ec.value());
  const auto payload = self.parent_path().parent_path() / "libexec" /
      "workers-normal-secure-worker" / "normal_secure_worker_payload";
  if (!std::filesystem::is_regular_file(payload, ec) || ec)
    return fail("installed workload unavailable", ec ? ec.value() : ENOENT);
  // No shell, arbitrary command, caller-controlled properties, or fallback.
  std::vector<std::string> args;
  if (seccomp) {
    args = {payload.string(), "--seccomp-only"};
  } else {
    args = {SYSTEMD_RUN_PATH, "--user", "--scope", "--collect",
            "--property=Delegate=yes", "--", payload.string()};
  }
  std::vector<char*> raw;
  raw.reserve(args.size() + 1);
  for (auto& arg : args) raw.push_back(arg.data());
  raw.push_back(nullptr);
  ::execv(raw.front(), raw.data());
  return fail("startup executable failed", errno);
}
