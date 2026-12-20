#pragma once
// Coverage-only calls into the real production parsers; no mock kernel state.
#include <cerrno>
#include <iostream>

extern "C" int workers_native_cgroup_coverage_probe(const char*, const char*);
extern "C" int workers_isolation_membership_coverage_probe(const char*, const char*);

inline int cgroup_membership_parser_cases() {
  struct Case { const char* name; const char* input; int native_error; const char* legacy_path; };
  const Case cases[] = {
    {"plain", "0::/user.slice/test.scope\n", 0, "/sys/fs/cgroup/user.slice/test.scope"},
    {"embedded dots", "0::/user.slice/worker..production\n", 0, "/sys/fs/cgroup/user.slice/worker..production"},
    {"leading dots", "0::/..worker/leaf\n", 0, "/sys/fs/cgroup/..worker/leaf"},
    {"trailing dots", "0::/user.slice/worker..\n", 0, "/sys/fs/cgroup/user.slice/worker.."},
    {"three dots", "0::/user.slice/...\n", 0, "/sys/fs/cgroup/user.slice/..."},
    {"parent at start", "0::/../foreign\n", EPERM, nullptr},
    {"parent in middle", "0::/user.slice/../foreign\n", EPERM, nullptr},
    {"parent at end", "0::/user.slice/..\n", EPERM, nullptr},
    {"dot component", "0::/user.slice/./leaf\n", EPERM, nullptr},
    {"double leading slash", "0:://foreign\n", EPERM, nullptr},
    {"empty middle component", "0::/user.slice//leaf\n", EPERM, nullptr},
    {"trailing slash", "0::/user.slice/\n", EPERM, nullptr},
    {"backslash", "0::/user.slice/worker\\name\n", EPERM, nullptr},
    {"root", "0::/\n", EPERM, "/sys/fs/cgroup/"},
    {"missing unified", "1:name=/legacy\n", ENOENT, nullptr},
    {"relative", "0::foreign\n", ENOENT, nullptr},
  };
  int passed = 0, failed = 0;
  for (const auto& test : cases) {
    const int native = workers_native_cgroup_coverage_probe("memory pids", test.input);
    const int legacy = workers_isolation_membership_coverage_probe(test.input, test.legacy_path);
    if (native != test.native_error || legacy != 0) {
      std::cerr << "FAIL membership " << test.name << ": native=" << native
                << " expected=" << test.native_error << " legacy_mismatch=" << legacy << '\n';
      ++failed;
    } else ++passed;
  }
  std::cout << "Cgroup membership parser contracts (both production parsers): "
            << passed << " PASS, " << failed << " FAIL\n";
  return failed != 0;
}
