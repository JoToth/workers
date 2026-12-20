#include "policy_launch.hpp"
#include <sys/resource.h>
#include <cstring>
#include <limits>
extern char** environ;
namespace Workers::process::detail {
Status prepare_policy_launch(const ProcessSpec& spec, const ProcessPolicy& policy,
                             const std::filesystem::path& launcher, Frame& configuration) {
    const auto& r = policy.resources;
    const auto& s = policy.sandbox;
    if (r.process_count || s.network_denied || s.filesystem_restricted || s.privileges_dropped || s.syscalls_restricted || s.namespaces_isolated)
        return {ErrorCode::unsupported_feature, "requested policy is not supported by this launcher"};
    if (!launcher.is_absolute() || launcher.native().find('\0') != std::string::npos || !spec.executable.is_absolute())
        return {ErrorCode::invalid_configuration, "policy launcher and target require absolute paths"};
    if ((r.open_files && *r.open_files < 4) || (r.cpu_seconds && *r.cpu_seconds == 0) || (r.address_space_bytes && *r.address_space_bytes == 0))
        return {ErrorCode::invalid_configuration, "invalid resource upper bound"};
    const std::optional<std::uint64_t> limits[]{r.open_files, r.cpu_seconds, r.address_space_bytes, r.core_bytes};
    for (const auto& limit : limits)
        if (limit && (*limit >= static_cast<std::uint64_t>(RLIM_INFINITY) || *limit > static_cast<std::uint64_t>(std::numeric_limits<rlim_t>::max())))
            return {ErrorCode::invalid_configuration, "resource upper bound is not representable"};
    if (spec.arguments.size() >= policy_entry_limit || spec.environment.size() > policy_entry_limit)
        return {ErrorCode::resource_limit, "policy launch entry budget exceeded"};
    configuration = {Type::request, 0, {}};
    auto append = [&](std::string_view value) {
        if (value.size() >= policy_config_limit - configuration.payload.size() || value.find('\0') != std::string_view::npos) return false;
        const auto* begin = reinterpret_cast<const std::byte*>(value.data());
        if (!value.empty()) configuration.payload.insert(configuration.payload.end(), begin, begin + value.size());
        configuration.payload.push_back(std::byte{0});
        return true;
    };
    std::size_t environment_count = spec.environment.size();
    if (spec.environment.empty()) {
        // Caller must not concurrently mutate the process environment.
        for (auto entry = environ; entry && *entry; ++entry)
            if (++environment_count > policy_entry_limit) return {ErrorCode::resource_limit, "policy launch environment entry budget exceeded"};
    }
    if (spec.arguments.size() + 1 + environment_count > policy_entry_limit)
        return {ErrorCode::resource_limit, "policy launch entry budget exceeded"};
    const Status too_large{ErrorCode::resource_limit, "policy launch configuration too large"};
    if (!append(policy_version)) return too_large;
    for (const auto& limit : limits) if (!append(limit ? std::to_string(*limit) : "-")) return too_large;
    if (!append(s.prevent_privilege_gain ? "1" : "0") || !append(std::to_string(spec.arguments.size() + 1)) ||
        !append(std::to_string(environment_count)) || !append(spec.executable.native())) return too_large;
    for (const auto& arg : spec.arguments) if (!append(arg)) return too_large;
    if (spec.environment.empty()) {
        for (auto entry = environ; entry && *entry; ++entry)
            if (!append(std::string_view(*entry, ::strnlen(*entry, policy_config_limit)))) return too_large;
    } else {
        for (const auto& entry : spec.environment) if (!append(entry)) return too_large;
    }
    return {};
}
}
