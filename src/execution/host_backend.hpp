#pragma once
#include <Workers/execution/components.hpp>
#include <Workers/worker/thread_pool.hpp>
#include <atomic>
#include <functional>
#include <stop_token>
#include <future>
#if defined(__linux__)
#include <pthread.h>
#include <sched.h>
#endif
#include "cgroup_access.hpp"
#include "host_lane_startup.hpp"
#include "native_affinity.hpp"
#if WORKERS_ENABLE_PROCESS_RUNTIME
#include "process_start_status.hpp"
#include "../process/body_cgroup.hpp"
#endif

namespace Workers::execution::detail {
// No alternate executor: this adapter owns the standalone ThreadPool.
class HostLease final : public LocalExecutionLease {
public:
    explicit HostLease(const ContextSpec& spec) : spec_(spec) {}
    ThreadType thread_type() const noexcept override { return spec_.thread_type; }
    std::span<const std::size_t> affinity() const noexcept override { return spec_.affinity; }
    bool supports_scheduling() const noexcept override { return true; }
    Status start() override {
        if (pool_) return {ErrorCode::invalid_state};
        if (spec_.cgroup.specified()) {
            auto status = CgroupAccess::validate_target(spec_.cgroup, spec_.placement);
            if (!status) return status;
        }
        try {
            Worker::ThreadPoolOptions options;
            options.thread_count = spec_.lanes;
            options.max_outstanding = spec_.max_outstanding;
            // Pin only after migration, before publishing any lane.
            members_.resize(spec_.lanes);
            auto initialize_affinity = [&](std::size_t i) {
                return native_affinity(member_request(spec_, i), spec_.strict_affinity, members_[i]);
            };
            // Preferred routing may be stolen; strict routing never is.
            // Per-lane priority and FIFO ties remain local to each lane.
            options.enable_steal = true;
            options.steal_preferred_only = true;
#if WORKERS_ENABLE_PROCESS_RUNTIME
            if (spec_.cgroup.specified()) {
                process::detail::BodyCgroup group;
                auto status = CgroupAccess::prepare_threads(spec_.cgroup, group, spec_.lanes);
                if (!status) return status;
                std::vector<pid_t> tids(spec_.lanes);
                auto started = start_host_lanes(std::move(options), [&](std::size_t i) {
                    auto attached = process_start_status(group.attach_current_thread(tids[i]));
                    return attached ? initialize_affinity(i) : attached;
                }, [&] { return process_start_status(group.verify_threads(tids)); });
                if (!started) return started.status();
                pool_ = std::move(started).value();
                return {};
            }
#endif
            auto started = start_host_lanes(std::move(options), initialize_affinity, [] { return Status{}; });
            if (!started) return started.status();
            pool_ = std::move(started).value();
            return {};
        } catch (...) { return {ErrorCode::startup_failed, Phase::startup}; }
    }
    AffinityMembers take_affinity() noexcept { return std::move(members_); }
    Status enqueue(std::packaged_task<void()> task) override {
        if (!pool_) return {ErrorCode::invalid_state};
        if (!pool_->push(std::move(task))) return {ErrorCode::resource_exhausted};
        return {};
    }
    Status enqueue_with_options(const SchedulingOptions& options, std::packaged_task<void()> task) override {
        if (!pool_) return {ErrorCode::invalid_state};
        if (!pool_->push({.strict=options.strict_routing, .priority=options.priority,
                          .routing_key=options.routing_key}, std::move(task))) return {ErrorCode::resource_exhausted};
        return {};
    }
    Status stop() override {
        if (!pool_) return {};
        if (!pool_->drain()) return {ErrorCode::would_deadlock, Phase::cleanup};
        pool_.reset();
        return {};
    }
private:
    ContextSpec spec_;
    std::unique_ptr<Worker::ThreadPool> pool_;
    AffinityMembers members_;
};
// A free application thread has no task queue, routing or admission permits.
// The Runtime still owns its lifecycle and the cgroup reservation.
class HostBodyLease final : public ExecutionLease {
public:
    HostBodyLease(const ContextSpec& spec, std::function<void(std::stop_token)> body)
        : spec_(spec), body_(std::move(body)) {}
    Status start() override {
        if (thread_.joinable()) return {ErrorCode::invalid_state};
        try {
#if WORKERS_ENABLE_PROCESS_RUNTIME
            std::unique_ptr<process::detail::BodyCgroup> group;
            if (spec_.cgroup.specified()) {
                group = std::make_unique<process::detail::BodyCgroup>();
                auto status = CgroupAccess::prepare_threads(spec_.cgroup, *group, 1);
                if (!status) return status;
            }
#endif
            members_.resize(1);
            std::promise<Status> ready;
            auto startup = ready.get_future();
            thread_ = std::jthread([this, ready = std::move(ready)
#if WORKERS_ENABLE_PROCESS_RUNTIME
                , group = std::move(group)
#endif
            ](std::stop_token token) mutable {
                Status status;
                try {
#if WORKERS_ENABLE_PROCESS_RUNTIME
                    if (group) {
                        pid_t tid{};
                        status = process_start_status(group->attach_current_thread(tid));
                        if (status) status = process_start_status(group->verify_threads({tid}));
                    }
#endif
                    if (status) status = native_affinity(spec_.affinity, spec_.strict_affinity, members_[0]);
                } catch (...) { status = {ErrorCode::startup_failed, Phase::startup}; }
                ready.set_value(status);
                if (!status) return;
                try { body_(token); result_.store(Outcome::returned); }
                catch (...) { result_.store(Outcome::failed); }
            });
            auto status = startup.get();
            if (!status) thread_.join();
            return status;
        } catch (...) { return {ErrorCode::startup_failed, Phase::startup}; }
    }
    Status stop() override {
        if (!thread_.joinable()) return {};
        if (thread_.get_id() == std::this_thread::get_id()) return {ErrorCode::would_deadlock, Phase::cleanup};
        thread_.request_stop();
        thread_.join();
        return {};
    }
    AffinityMembers take_affinity() noexcept { return std::move(members_); }
    void request_stop() noexcept { thread_.request_stop(); }
    [[nodiscard]] bool running() const noexcept { return result_.load() == Outcome::running; }
    ThreadType thread_type() const noexcept { return spec_.thread_type; }
    std::span<const std::size_t> affinity() const noexcept { return spec_.affinity; }
    [[nodiscard]] std::optional<Status> result() const noexcept {
        switch (result_.load()) {
            case Outcome::returned: return Status{};
            case Outcome::failed: return Status{ErrorCode::task_failed};
            default: return std::nullopt;
        }
    }
private:
    ContextSpec spec_;
    std::function<void(std::stop_token)> body_;
    enum class Outcome { running, returned, failed };
    std::atomic<Outcome> result_{Outcome::running};
    AffinityMembers members_;
    // Last member: join before destroying callable, spec and outcome.
    std::jthread thread_;
};
class HostFactory final : public ExecutionFactory {
public:
    Status validate(const ContextSpec& spec) override {
        if (spec.placement != Placement::host ||
            (spec.isolation != IsolationRequirement::none &&
             !(spec.isolation == IsolationRequirement::required && spec.cgroup.specified())))
            return {ErrorCode::unsupported_feature, Phase::configuration};
        if (spec.cgroup.specified()) {
            auto status = CgroupAccess::validate_target(spec.cgroup, spec.placement);
            if (!status) return status;
        }
        if (!spec.lanes || !spec.max_outstanding || spec.lanes > 64 ||
            (spec.thread_type != ThreadType::pooled && spec.thread_type != ThreadType::dedicated) ||
            (spec.thread_type == ThreadType::dedicated && spec.lanes != 1))
            return {ErrorCode::invalid_configuration, Phase::configuration};
#if !defined(__linux__)
        if (!spec.affinity.empty()) return {ErrorCode::unsupported_feature, Phase::configuration};
#endif
        return {};
    }
    lease_provision_t provision(const ContextSpec& spec) override {
        auto valid = validate(spec);
        if (!valid) return valid;
        return std::unique_ptr<ExecutionLease>(std::make_unique<HostLease>(spec));
    }
};
} // namespace Workers::execution::detail
