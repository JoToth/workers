#pragma once
#include <Workers/execution/types.hpp>
#include "../worker/native_affinity.hpp"
#include <algorithm>
namespace Workers::execution::detail {
using Workers::detail::AffinityMembers;
inline Status native_affinity(const std::vector<std::size_t>& requested, bool strict,
                              std::vector<std::size_t>& effective) {
    using R = Workers::detail::NativeAffinityResult;
    switch (Workers::detail::native_affinity(requested, strict, effective)) {
        case R::ok: return {};
        case R::invalid: return {ErrorCode::invalid_configuration, Phase::configuration};
        case R::unsupported: return {ErrorCode::unsupported_feature, Phase::configuration};
        default: return {ErrorCode::startup_failed, Phase::startup};
    }
}
inline std::vector<std::size_t> member_request(const ContextSpec& spec, std::size_t index) {
    if (spec.placement == Placement::host && spec.lanes > 1 && !spec.affinity.empty())
        return {spec.affinity[index % spec.affinity.size()]};
    return spec.affinity;
}
inline AffinityReport affinity_report(ContextId id, const ContextSpec& spec, const AffinityMembers& members) {
    AffinityReport report{spec.affinity, {}, members, {}};
    for (std::size_t i = 0; i < members.size(); ++i) {
        const auto& actual = members[i];
        report.effective.insert(report.effective.end(), actual.begin(), actual.end());
        auto requested = member_request(spec, i);
        std::vector<std::size_t> excluded;
        for (auto cpu : requested) if (std::find(actual.begin(), actual.end(), cpu) == actual.end()) excluded.push_back(cpu);
        if (!excluded.empty()) report.warnings.push_back({id, i, std::move(requested), actual, std::move(excluded)});
    }
    std::sort(report.effective.begin(), report.effective.end());
    report.effective.erase(std::unique(report.effective.begin(), report.effective.end()), report.effective.end());
    return report;
}
}
