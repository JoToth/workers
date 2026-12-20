// White-box reference controls for missing observations; not kernel attestation.
// Include the actual application translation unit without exposing a public API.
#define main secure_sandbox_application_main
#include "../../../examples/applications/secure_sandbox/main.cpp"
#undef main

int main() {
  // Negative PID cannot identify a Linux /proc process.
  if (membership(-1).has_value()) return 1;
  char directory[] = "/tmp/workers-observation-contract-XXXXXX";
  if (!::mkdtemp(directory)) return 2;
  const fs::path path(directory);
  struct Cleanup {
    fs::path path;
    ~Cleanup() { std::error_code ec; fs::remove_all(path, ec); }
  } cleanup{path};
  if (events(path).has_value()) return 3;
  {
    std::ofstream out(path / "pids.events");
    out << "other 7\n";
    if (!out) return 4;
  }
  if (events(path).has_value()) return 5;
  {
    std::ofstream out(path / "pids.events");
    out << "max invalid\n";
    if (!out) return 6;
  }
  if (events(path).has_value()) return 7;
  {
    std::ofstream out(path / "pids.events");
    out << "other 7\nmax 0\n";
    if (!out) return 8;
  }
  if (events(path) != 0ULL) return 9;
  std::cout << "PASS: missing and malformed observation reference controls 5/5 (not kernel evidence)\n";
}
