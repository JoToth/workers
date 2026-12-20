#pragma once
#include <Workers/execution/types.hpp>
#include <atomic>
#include <chrono>
#include <concepts>
#include <functional>
#include <stop_token>
#include <future>
#include <type_traits>
#include <memory>
#include <variant>

namespace Workers::execution {

// Local request ticket. Waiting is observational; cancellation is explicit.
template<class T>
using task_outcome_t = std::conditional_t<std::is_void_v<T>, Status, Result<T>>;

namespace detail {
// Convert a relative timeout once, before lazy startup or selection.
template<class Options> Status normalize_deadline(Options& options, bool cooperative,
    std::chrono::steady_clock::time_point started = std::chrono::steady_clock::now()) {
    using Clock = std::chrono::steady_clock;
    if (options.timeout_action != TimeoutAction::keep_running && options.timeout_action != TimeoutAction::request_stop)
        return {ErrorCode::invalid_configuration};
    if (options.deadline && options.timeout) return {ErrorCode::invalid_configuration};
    if (options.timeout) {
        const auto duration = *options.timeout;
        if (duration < Clock::duration::zero()) return {ErrorCode::invalid_configuration};
        if (duration != Clock::duration::zero()) {
            if (started > Clock::time_point::max() - duration) return {ErrorCode::invalid_configuration};
            options.deadline = started + duration;
            options.timeout.reset();
        }
        // Preserve the explicit zero marker until dispatch so a caller-side
        // normalization cannot accidentally re-enable an inherited default.
    }
    if (!options.deadline)
        return options.timeout_action == TimeoutAction::keep_running ? Status{} : Status{ErrorCode::invalid_configuration};
    if (*options.deadline <= Clock::now()) return {ErrorCode::deadline_exceeded};
    if (options.timeout_action == TimeoutAction::request_stop && !cooperative) return {ErrorCode::unsupported_feature};
    return {};
}
// Preserve the meaning of existing nullary callables, including generic lambdas.
template<class F, bool = std::invocable<std::decay_t<F>&>> struct CallableTraits {};
template<class F> struct CallableTraits<F, true> {
    using result_type = std::invoke_result_t<std::decay_t<F>&>;
    static constexpr bool cooperative = false;
};
template<class F> requires std::invocable<std::decay_t<F>&, std::stop_token>
struct CallableTraits<F, false> {
    using result_type = std::invoke_result_t<std::decay_t<F>&, std::stop_token>;
    static constexpr bool cooperative = true;
};
template<class F> using callable_result_t = typename CallableTraits<F>::result_type;
template<class F> concept LocalCallable = std::is_constructible_v<std::decay_t<F>, F> &&
    requires { typename CallableTraits<F>::result_type; } &&
    (!std::is_reference_v<callable_result_t<F>>);

// Only non-throwing storage types enter the promise. In particular a user
// result's throwing move must not run inside the future implementation's
// once-only publication operation. Error outcomes need no extra allocation.
template<class T> inline constexpr bool direct_task_storage =
    std::is_nothrow_move_constructible_v<task_outcome_t<T>>;
template<class T> using task_storage_t = std::conditional_t<direct_task_storage<T>, task_outcome_t<T>,
    std::variant<Status, std::unique_ptr<task_outcome_t<T>>>>;

// The queued callable owns this control; tickets only observe it weakly.
// Dropping a backend's callable without executing it still breaks the promise.
// Outcome arbitration does not release the physical admission permit.
template<class T> class TaskCompletion {
    static_assert(std::is_nothrow_move_constructible_v<task_storage_t<T>>);
    enum class Stage { queued, running, terminal };
public:
    explicit TaskCompletion(bool cooperative,
                            std::optional<std::chrono::steady_clock::time_point> deadline = {},
                            TimeoutAction action = TimeoutAction::keep_running)
        : cooperative_(cooperative), deadline_(deadline), action_(action),
          stop_(cooperative ? std::stop_source{} : std::stop_source{std::nostopstate}) {}
    std::future<task_storage_t<T>> future() { return promise_.get_future(); }
    bool begin() {
        if (expire_if_due()) return false;
        auto expected = Stage::queued;
        return stage_.compare_exchange_strong(expected, Stage::running);
    }
    std::stop_token token() const noexcept { return stop_.get_token(); }
    void finish(task_outcome_t<T> outcome) {
        if (expire_if_due()) return;
        auto expected = Stage::running;
        if (!stage_.compare_exchange_strong(expected, Stage::terminal)) return;
        if constexpr (direct_task_storage<T>) {
            promise_.set_value(std::move(outcome));
        } else {
            if (!outcome) {
                promise_.set_value(outcome.status());
                return;
            }
            task_storage_t<T> stored{Status{ErrorCode::task_failed}};
            try { stored = std::make_unique<task_outcome_t<T>>(std::move(outcome)); }
            catch (...) { /* publish the allocation-free failure below */ }
            promise_.set_value(std::move(stored));
        }
    }
    // The timer arbitrates with dispatch, cancellation and completion.
    void expire() {
        auto stage = stage_.load();
        do {
            if (stage == Stage::terminal) return;
        } while (!stage_.compare_exchange_weak(stage, Stage::terminal));
        promise_.set_value(Status{ErrorCode::deadline_exceeded});
        if (stage == Stage::running && action_ == TimeoutAction::request_stop) stop_.request_stop();
    }
    Status cancel() {
        auto stage = stage_.load();
        for (;;) {
            if (stage == Stage::terminal) return {ErrorCode::invalid_state};
            if (stage == Stage::running && !cooperative_) return {ErrorCode::unsupported_feature};
            if (stage_.compare_exchange_weak(stage, Stage::terminal)) break;
        }
        promise_.set_value(Status{ErrorCode::cancelled});
        // Stop callbacks run on the cancelling thread, outside library locks.
        if (stage == Stage::running) stop_.request_stop();
        return {};
    }
private:
    bool expire_if_due() {
        if (!deadline_ || std::chrono::steady_clock::now() < *deadline_) return false;
        expire();
        return true;
    }
    const bool cooperative_;
    const std::optional<std::chrono::steady_clock::time_point> deadline_;
    const TimeoutAction action_;
    std::stop_source stop_;
    std::atomic<Stage> stage_{Stage::queued};
    std::promise<task_storage_t<T>> promise_;
};
} // namespace detail

template<class T> class Request {
public:
    Request(Request&& other) noexcept
        : id_(std::exchange(other.id_, {})), future_(std::move(other.future_)),
          completion_(std::move(other.completion_)),
          admission_(std::exchange(other.admission_, Status{ErrorCode::result_consumed})) {}
    Request& operator=(Request&& other) noexcept {
        if (this != &other) {
            id_ = std::exchange(other.id_, {});
            future_ = std::move(other.future_);
            completion_ = std::move(other.completion_);
            admission_ = std::exchange(other.admission_, Status{ErrorCode::result_consumed});
        }
        return *this;
    }
    // Admission status is distinct from the eventual task outcome.
    [[nodiscard]] static Request rejected(Status status) {
        return Request(status ? Status{ErrorCode::invalid_configuration} : status);
    }
    [[nodiscard]] explicit operator bool() const noexcept { return bool(admission_); }
    [[nodiscard]] Status status() const noexcept { return admission_; }
    [[nodiscard]] auto error() const { return admission_.error(); }
    Request(const Request&) = delete;
    Request& operator=(const Request&) = delete;
    [[nodiscard]] RequestId id() const noexcept { return id_; }
    [[nodiscard]] bool ready() const {
        return future_.valid() && future_.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
    }
    [[nodiscard]] bool wait_until(std::chrono::steady_clock::time_point deadline) const {
        return future_.valid() && future_.wait_until(deadline) == std::future_status::ready;
    }
    // Queued tasks are skipped; running token-aware tasks receive a stop request.
    // A successful cancellation publishes a terminal outcome, not physical retirement.
    [[nodiscard]] Status cancel() const {
        if (!admission_) return admission_;
        auto completion = completion_.lock();
        if (!completion) return {ErrorCode::invalid_state};
        return completion->cancel();
    }
    // Serialize ticket access; a pending read does not consume the ticket.
    [[nodiscard]] task_outcome_t<T> take_result() {
        if (!admission_) return admission_;
        if (!future_.valid()) return Status{ErrorCode::result_consumed};
        if (!ready()) return Status{ErrorCode::busy};
        try {
            if constexpr (detail::direct_task_storage<T>) {
                return future_.get();
            } else {
                auto stored = future_.get();
                if (auto* status = std::get_if<Status>(&stored)) return *status;
                return std::move(*std::get<std::unique_ptr<task_outcome_t<T>>>(stored));
            }
        } catch (const std::future_error& e) {
            return Status{e.code() == std::make_error_code(std::future_errc::broken_promise)
                ? ErrorCode::boundary_lost : ErrorCode::task_failed};
        } catch (...) { return Status{ErrorCode::task_failed}; }
    }
private:
    friend class Runtime;
    Request(RequestId id, std::future<detail::task_storage_t<T>> future, std::weak_ptr<detail::TaskCompletion<T>> completion)
        : id_(id), future_(std::move(future)), completion_(std::move(completion)) {}
    explicit Request(Status status) : admission_(status) {}
    RequestId id_;
    std::future<detail::task_storage_t<T>> future_;
    std::weak_ptr<detail::TaskCompletion<T>> completion_;
    Status admission_{};
};
template<class T> using request_result_t = Result<Request<T>>;
using request_id_result_t = Result<RequestId>;

} // namespace Workers::execution
