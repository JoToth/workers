#pragma once
#include <filesystem>

namespace faults {
enum class Point { none, pin_runner, migrate, enable, enable_readback, disable, restore, remove };
// At most two one-shot errors (possibly at the same point), limited to a
// test-owned root/runner. Only the single-threaded
// fixture process may arm them. Calls not matching the exact point pass through.
void arm(const std::filesystem::path& root, const std::filesystem::path& runner,
         Point first, int first_error, Point second = Point::none, int second_error = 0);
struct Hits { unsigned first, second; bool enabled_by_kernel; };
Hits disarm() noexcept;
}
