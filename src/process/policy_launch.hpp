#pragma once
#include <Workers/process/policy_process_worker.hpp>
#include "protocol.hpp"
#include <string_view>
namespace Workers::process::detail {
inline constexpr std::size_t policy_config_limit = 64u * 1024u;
inline constexpr std::size_t policy_entry_limit = 1024;
inline constexpr std::string_view policy_version = "workers-policy-v1";
[[nodiscard]] Status prepare_policy_launch(const ProcessSpec&, const ProcessPolicy&, const std::filesystem::path&, Frame&);
}
