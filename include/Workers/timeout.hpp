#pragma once

#include <chrono>
#include <optional>

namespace Workers {
// An unset value inherits its enclosing configuration. Explicit zero and
// off both disable the time limit. Invalid durations remain distinguishable
// from off, so the receiving operation can reject the configuration.
class timeout {
public:
    using duration = std::chrono::steady_clock::duration;
    struct off_t {};
    inline static constexpr off_t off{};

    constexpr timeout() noexcept = default;
    constexpr timeout(off_t) noexcept : value_(duration::zero()) {}
    template<class Rep, class Period>
    constexpr timeout(std::chrono::duration<Rep, Period> value) noexcept {
        using wide = std::chrono::duration<long double, duration::period>;
        const auto ticks = wide(value).count();
        if (!(ticks >= 0 && ticks < static_cast<long double>(duration::max().count()))) {
            value_ = duration{-1};
            return;
        }
        auto count = static_cast<duration::rep>(ticks);
        if (static_cast<long double>(count) < ticks) ++count;
        value_ = duration{count};
    }
    [[nodiscard]] constexpr bool specified() const noexcept { return value_.has_value(); }
    [[nodiscard]] constexpr bool valid() const noexcept { return !value_ || *value_ >= duration::zero(); }
    [[nodiscard]] constexpr bool disabled() const noexcept { return value_ && *value_ == duration::zero(); }
    [[nodiscard]] constexpr std::optional<duration> duration_value() const noexcept { return value_; }
    [[nodiscard]] constexpr timeout or_else(timeout fallback) const noexcept { return specified() ? *this : fallback; }
private:
    std::optional<duration> value_;
};

struct ProcessTimeoutOptions {
    inline static constexpr std::chrono::milliseconds default_startup{2000}, default_request{1000},
        default_shutdown{1000}, default_termination{0}, default_reap{1000};
    timeout startup, request, shutdown, termination, reap;
    [[nodiscard]] constexpr bool specified() const noexcept {
        return startup.specified() || request.specified() || shutdown.specified() || termination.specified() || reap.specified();
    }
};
struct ThreadTimeoutOptions {
    inline static constexpr timeout default_task{timeout::off};
    timeout task;
};
struct TransportTimeoutOptions {
    inline static constexpr std::chrono::milliseconds default_handshake{2000}, default_frame{2000};
    timeout handshake, frame;
    [[nodiscard]] constexpr bool specified() const noexcept { return handshake.specified() || frame.specified(); }
};
struct TimeoutOptions {
    ProcessTimeoutOptions process;
    ThreadTimeoutOptions thread;
    TransportTimeoutOptions transport;
};
namespace detail {
// Existing process/TLS mechanisms use whole milliseconds. Round a positive
// fractional millisecond up, never to the disabled sentinel.
[[nodiscard]] constexpr std::chrono::milliseconds timeout_milliseconds(
    timeout value, std::chrono::milliseconds inherited) noexcept {
    if (!value.specified()) return inherited;
    if (!value.valid()) return std::chrono::milliseconds{-1};
    return std::chrono::ceil<std::chrono::milliseconds>(*value.duration_value());
}
} // namespace detail
} // namespace Workers
