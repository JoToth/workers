#pragma once
#include <atomic>
#include <cstdint>
#include <limits>
#include <optional>
#include <stdexcept>

namespace Workers::execution::detail {
// Internal sequence used for both instance and object identity. The starting
// value is injectable for boundary tests, not exposed by the public Runtime.
class IdentitySequence {
public:
    explicit IdentitySequence(std::uint64_t first) : next_(first) {}
    [[nodiscard]] std::optional<std::uint64_t> next() noexcept {
        auto value = next_.load(std::memory_order_relaxed);
        while (value != std::numeric_limits<std::uint64_t>::max()) {
            if (next_.compare_exchange_weak(value, value + 1, std::memory_order_relaxed)) return value;
        }
        return std::nullopt;
    }
    [[nodiscard]] std::uint64_t next_or_throw() {
        auto value = next();
        if (!value) throw std::overflow_error("Runtime identities exhausted");
        return *value;
    }
private:
    std::atomic<std::uint64_t> next_;
};
} // namespace Workers::execution::detail
