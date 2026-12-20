#pragma once
#include <Workers/process/process_worker.hpp>
#include <utility>

namespace Workers::process::detail {
// Caller serializes access with the pending-state mutex.
template<class Pending>
[[nodiscard]] bool complete_pending_once(Pending& pending, Response result) {
    if (pending.done) return false;
    pending.response = std::move(result);
    pending.done = true;
    pending.cv.notify_one();
    return true;
}
} // namespace Workers::process::detail
