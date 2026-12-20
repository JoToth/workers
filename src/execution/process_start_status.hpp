#pragma once
#include <Workers/execution/types.hpp>
#include <Workers/process/process_worker.hpp>
namespace Workers::execution::detail {
inline Status process_start_status(const process::Status& status) {
    if (status) return {};
    if (status.code == process::ErrorCode::policy_verification_failed)
        return {ErrorCode::policy_verification_failed, Phase::startup};
    if (status.code == process::ErrorCode::unsupported_feature)
        return {ErrorCode::unsupported_feature, Phase::configuration};
    if (status.code == process::ErrorCode::invalid_configuration)
        return {ErrorCode::invalid_configuration, Phase::configuration};
    if (status.code == process::ErrorCode::resource_limit)
        return {ErrorCode::resource_exhausted, Phase::startup};
    return {ErrorCode::startup_failed, Phase::startup};
}
}
