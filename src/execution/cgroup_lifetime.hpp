#pragma once
#include <Workers/execution/types.hpp>
#include <mutex>

namespace Workers::execution::detail {
// Logical reference lifetime, independent of kernel resource operations.
// Caller holds mutex for all *_locked operations, including native retirement.
class CgroupLifetime {
public:
    std::mutex mutex;
    [[nodiscard]] Status status_locked() const noexcept {
        return removed_ ? Status{ErrorCode::stale_handle} : Status{};
    }
    void acquire_locked() noexcept { ++users_; }
    void release_locked() noexcept { --users_; }
    [[nodiscard]] Status can_retire_locked() const noexcept {
        if (removed_) return {ErrorCode::stale_handle};
        if (users_) return {ErrorCode::busy, Phase::cleanup};
        return {};
    }
    [[nodiscard]] Status retire_locked() noexcept {
        if (auto status = can_retire_locked(); !status) return status;
        removed_ = true;
        return {};
    }
private:
    bool removed_{};
    std::size_t users_{};
};
}
