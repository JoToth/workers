#pragma once
#include <filesystem>
#include <system_error>
namespace Workers::process::detail {
// This is an observable rejection guard, not synchronization against
// application-created threads. The caller must guarantee a quiescent,
// single-threaded parent and compatible fork handlers at each start.
inline bool single_threaded_body_parent() {
    std::error_code ec;
    std::filesystem::directory_iterator it("/proc/self/task", ec), end;
    if (ec || it == end) return false;
    it.increment(ec);
    return !ec && it == end;
}
} // namespace Workers::process::detail
