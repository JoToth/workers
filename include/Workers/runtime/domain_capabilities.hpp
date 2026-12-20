#pragma once

#include <cstdint>
#include <initializer_list>

namespace Workers::runtime {

// Logical admission permissions, not Linux security or syscall enforcement.
enum class Capability : std::uint8_t {
  create_domain,
  filesystem_read,
  filesystem_write,
  network_egress,
  host_api,
  process_spawn,  // logical permission to initiate an OS-backed ProcessPool
  message_send,   // logical permission to send via the policy messaging adapter
  message_receive, // logical permission to receive from another domain (Slice 05)
};

class CapabilitySet final {
 public:
  [[nodiscard]] static constexpr CapabilitySet of(std::initializer_list<Capability> values) noexcept {
    CapabilitySet set;
    for (const auto value : values) set.bits_ |= bit(value);
    return set;
  }

  [[nodiscard]] constexpr bool contains(Capability value) const noexcept {
    return (bits_ & bit(value)) != 0;
  }

  [[nodiscard]] constexpr bool is_subset_of(CapabilitySet other) const noexcept {
    return (bits_ & ~other.bits_) == 0;
  }

  friend constexpr bool operator==(CapabilitySet, CapabilitySet) noexcept = default;

 private:
  friend class DomainTree;
  constexpr void remove(Capability value) noexcept { bits_ &= ~bit(value); }

  [[nodiscard]] static constexpr std::uint32_t bit(Capability value) noexcept {
    return std::uint32_t{1} << static_cast<std::uint8_t>(value);
  }
  std::uint32_t bits_ = 0;
};

} // namespace Workers::runtime
