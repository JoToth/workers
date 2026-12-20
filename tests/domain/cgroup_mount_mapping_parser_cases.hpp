#pragma once
#include <iostream>

extern "C" int workers_native_cgroup_mount_parser_coverage_probe(const char*, const char*, const char*, unsigned);
extern "C" int workers_native_cgroup_mount_identity_coverage_probe(const char*);

inline int cgroup_mount_mapping_parser_cases() {
  struct Case { const char* name; const char* mountinfo; const char* membership; const char* expected; unsigned records; };
  const Case cases[] = {
    {"conventional", "12 1 0:42 / /sys/fs/cgroup rw - cgroup2 cgroup rw\n", "/owned/leaf", "/sys/fs/cgroup/owned/leaf", 1},
    {"rooted exact", "12 1 0:42 /owned/leaf /sys/fs/cgroup rw - cgroup2 cgroup rw\n", "/owned/leaf", "/sys/fs/cgroup", 1},
    {"rooted descendant", "12 1 0:42 /owned /sys/fs/cgroup rw - cgroup2 cgroup rw\n", "/owned/leaf", "/sys/fs/cgroup/leaf", 1},
    {"alternate", "12 1 0:42 /owned /tmp/alias rw shared:2 - cgroup2 cgroup rw\n", "/owned/leaf", "/tmp/alias/leaf", 1},
    {"component boundary", "12 1 0:42 /owned /tmp/alias rw - cgroup2 cgroup rw\n", "/owned-other/leaf", nullptr, 1},
    {"ancestor out of view", "12 1 0:42 /owned/leaf /tmp/alias rw - cgroup2 cgroup rw\n", "/owned", nullptr, 1},
    {"hierarchy root", "12 1 0:42 / /tmp/alias rw - cgroup2 cgroup rw\n", "/", "/tmp/alias", 1},
    {"mountpoint root", "12 1 0:42 /owned / rw - cgroup2 cgroup rw\n", "/owned/leaf", "/leaf", 1},
    {"wrong type", "12 1 0:42 / /tmp/alias rw - tmpfs tmpfs rw\n", "/owned", nullptr, 0},
    {"truncated prefix", "12 1 0:42 /\n", "/owned", nullptr, 0},
    {"missing separator", "12 1 0:42 / /tmp/alias rw cgroup2 cgroup rw\n", "/owned", nullptr, 0},
    {"truncated tail", "12 1 0:42 / /tmp/alias rw - cgroup2\n", "/owned", nullptr, 0},
    {"invalid ID", "bad 1 0:42 / /tmp/alias rw - cgroup2 cgroup rw\n", "/owned", nullptr, 0},
    {"partial ID", "12bad 1 0:42 / /tmp/alias rw - cgroup2 cgroup rw\n", "/owned", nullptr, 0},
    {"zero ID", "0 1 0:42 / /tmp/alias rw - cgroup2 cgroup rw\n", "/owned", nullptr, 0},
    {"unsafe root", "12 1 0:42 /../foreign /tmp/alias rw - cgroup2 cgroup rw\n", "/owned", nullptr, 0},
    {"unsafe mountpoint", "12 1 0:42 / /tmp/../alias rw - cgroup2 cgroup rw\n", "/owned", nullptr, 0},
    {"escaped path not supported", "12 1 0:42 / /tmp/alias\\040space rw - cgroup2 cgroup rw\n", "/owned", nullptr, 0},
    {"dotted names", "12 1 0:42 /owned..scope /tmp/view..scope rw - cgroup2 cgroup rw\n", "/owned..scope/leaf", "/tmp/view..scope/leaf", 1},
  };
  int passed = 0, failed = 0;
  for (const auto& test : cases) {
    if (workers_native_cgroup_mount_parser_coverage_probe(test.mountinfo, test.membership, test.expected, test.records)) {
      std::cerr << "FAIL mount parser " << test.name << '\n'; ++failed;
    } else ++passed;
  }
  std::cout << "Cgroup mount mapping parser contracts: " << passed << " PASS, " << failed << " FAIL\n";
  return failed != 0;
}
