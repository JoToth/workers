#pragma once
#include <Workers/runtime/linux_isolation.hpp>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <vector>
#include <unistd.h>

namespace Workers::runtime::isolation_launch_detail {
inline constexpr int status_slot = 3, gate_slot = 4, config_slot = 5, first_ipc_slot = 6;
inline constexpr std::size_t max_config = 8 * 1024 * 1024, max_mappings = 1024;
inline constexpr std::uint32_t magic = 0x57494c31; // WIL1, native same-build protocol
struct SetupError { int code; }; // zero: setup ready; EOF after ready: exec boundary
struct Config {
  IsolationPolicy policy;
  std::size_t fault_stage{};
  std::vector<int> targets;
  std::vector<std::string> arguments, environment;
};
struct Encoder {
  std::vector<char> bytes;
  bool ok = true;
  void number(std::uint32_t n) {
    if (bytes.size() > max_config - sizeof(n)) { ok = false; return; }
    const auto* p = reinterpret_cast<const char*>(&n);
    bytes.insert(bytes.end(), p, p + sizeof(n));
  }
  void string(const std::string& value) {
    if (value.size() > max_config || bytes.size() > max_config - value.size()) { ok = false; return; }
    number(static_cast<std::uint32_t>(value.size()));
    if (!ok || bytes.size() > max_config - value.size()) { ok = false; return; }
    bytes.insert(bytes.end(), value.begin(), value.end());
  }
  template<class Range> void strings(const Range& values) {
    if (values.size() > max_config / 4) { ok = false; return; }
    number(static_cast<std::uint32_t>(values.size()));
    for (const auto& value : values) string(value);
  }
};
struct Decoder {
  const std::vector<char>& bytes;
  std::size_t pos{};
  bool ok = true;
  std::uint32_t number() {
    std::uint32_t n{};
    if (bytes.size() - pos < sizeof(n)) { ok = false; return 0; }
    std::memcpy(&n, bytes.data() + pos, sizeof(n)); pos += sizeof(n); return n;
  }
  std::string string() {
    const auto n = number();
    if (!ok || n > bytes.size() - pos) { ok = false; return {}; }
    std::string value(bytes.data() + pos, n); pos += n;
    if (value.find('\0') != std::string::npos) ok = false;
    return value;
  }
  std::vector<std::string> strings() {
    const auto n = number();
    if (!ok || n > (bytes.size() - pos) / 4) { ok = false; return {}; }
    std::vector<std::string> result;
    result.reserve(n);
    for (std::uint32_t i = 0; ok && i < n; ++i) result.push_back(string());
    return result;
  }
};
inline Encoder encode(const Config& c) {
  Encoder e;
  e.number(magic);
  e.number(static_cast<std::uint32_t>(c.fault_stage));
  std::uint32_t mask = 0;
  for (auto r : c.policy.mandatory) mask |= 1u << static_cast<unsigned>(r);
  e.number(mask); e.number(c.policy.private_root_enabled);
  e.number(c.policy.syscall_denial ? 1 : 0);
  if (c.policy.syscall_denial) { e.number(c.policy.syscall_denial->first); e.number(c.policy.syscall_denial->second); }
  e.strings(c.policy.forbidden_host_paths);
  e.number(static_cast<std::uint32_t>(c.targets.size()));
  for (int target : c.targets) e.number(target);
  e.strings(c.arguments); e.strings(c.environment);
  return e;
}
inline bool decode(const std::vector<char>& bytes, Config& c) {
  Decoder d{bytes};
  if (d.number() != magic) return false;
  c.fault_stage = d.number();
  const auto mask = d.number(), root = d.number(), denial = d.number();
  if (mask == 0 || mask & ~255u || root > 1 || denial > 1) return false;
  for (unsigned i = 0; i < 8; ++i) if (mask & (1u << i)) c.policy.require(static_cast<IsolationRequirement>(i));
  c.policy.private_root_enabled = root != 0;
  if (denial) {
    const auto nr = d.number(), error = d.number();
    if (nr > static_cast<unsigned>(std::numeric_limits<int>::max()) || error == 0 || error > 4095) return false;
    c.policy.syscall_denial = {static_cast<int>(nr), static_cast<int>(error)};
  }
  for (auto& path : d.strings()) c.policy.forbidden_host_paths.insert(std::move(path));
  const auto n = d.number();
  if (!d.ok || n > max_mappings) return false;
  int previous = 2;
  for (std::uint32_t i = 0; i < n; ++i) {
    const auto target = d.number();
    if (target >= static_cast<unsigned>(std::numeric_limits<int>::max()) || target <= static_cast<unsigned>(previous)) return false;
    previous = static_cast<int>(target); c.targets.push_back(previous);
  }
  c.arguments = d.strings(); c.environment = d.strings();
  return d.ok && d.pos == bytes.size() && !c.arguments.empty() && !c.arguments.front().empty();
}
} // namespace Workers::runtime::isolation_launch_detail
