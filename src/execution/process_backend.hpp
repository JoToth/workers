#pragma once
#include <Workers/execution/components.hpp>
#include <Workers/process/process_worker.hpp>
#include <Workers/process/process_pool.hpp>
#include "../process/body_cgroup.hpp"
#include "cgroup_access.hpp"
#include "process_start_status.hpp"
#include "native_affinity.hpp"

namespace Workers::execution::detail {
inline Status process_stop_status(const process::Status& status) {
    if (status) return {};
    if (status.code == process::ErrorCode::shutdown_timeout || status.code == process::ErrorCode::reap_timeout)
        return {ErrorCode::deadline_exceeded, Phase::cleanup};
    return {ErrorCode::termination_failed, Phase::cleanup};
}
inline Status process_body_status(const process::ProcessExit& result) {
    if (result.kind == process::ExitKind::terminated_by_parent) return {ErrorCode::cancelled};
    return result.kind == process::ExitKind::exited && result.exit_code == 0
        ? Status{} : Status{ErrorCode::task_failed};
}
// Ordinary OS process ownership, not a task transport.
class ProcessLease final : public ExecutionLease {
public:
    explicit ProcessLease(process::ProcessSpec spec, std::function<void()> body = {}, CgroupHandle cgroup = {}, std::vector<std::size_t> affinity = {}, bool strict = false)
        : worker_(std::move(spec)), body_(std::move(body)), cgroup_(std::move(cgroup)), affinity_(std::move(affinity)), strict_(strict) {}
    Status start() override {
        if (!cgroup_.specified() && affinity_.empty()) {
            // fork inherits the caller mask; no barrier or IPC is needed
            // when neither migration nor an explicit mask is requested.
            members_.resize(1);
            auto observed = native_affinity({}, false, members_[0]);
            if (!observed) {
                if (body_) return observed;
                // Preserve ordinary posix_spawn compatibility when no mask or
                // cgroup was requested and the inherited mask cannot be read.
                members_.clear();
            }
            return process_start_status(body_ ? worker_.start_body(body_) : worker_.start());
        }
        process::detail::BodyCgroup gate;
        auto prepared = cgroup_.specified() ? CgroupAccess::prepare(cgroup_, gate, 1) : process_start_status(gate.prepare_affinity(1));
        if (!prepared) return prepared;
        gate.configure_affinity(affinity_, strict_);
        auto status = body_ ? worker_.start_body(body_, &gate) : worker_.start_executable(gate);
        if (status && body_) status = gate.release();
        if (status) members_ = gate.take_affinity();
        return process_start_status(status);
    }
    AffinityMembers take_affinity() noexcept { return std::move(members_); }
    Status stop() override {
        return process_stop_status(worker_.shutdown());
    }
    [[nodiscard]] bool running() const noexcept { return worker_.state() == process::State::running; }
    [[nodiscard]] bool failed() const noexcept { return worker_.state() == process::State::failed; }
    [[nodiscard]] std::optional<process::ProcessExit> exit() const noexcept { return worker_.exit(); }
    [[nodiscard]] std::optional<Status> body_result() const noexcept {
        if (!body_) return std::nullopt;
        const auto result = worker_.exit();
        if (!result) return std::nullopt;
        return process_body_status(*result);
    }
private:
    process::ProcessWorker worker_;
    std::function<void()> body_;
    CgroupHandle cgroup_;
    std::vector<std::size_t> affinity_;
    bool strict_{};
    AffinityMembers members_;
};
// An explicit group runs the same body once in each independently owned
// process. ProcessPool retains sole ownership, rollback and reaping.
class ProcessGroupLease final : public ExecutionLease {
public:
    ProcessGroupLease(process::ProcessSpec spec, std::size_t count, std::function<void()> body, CgroupHandle cgroup = {}, std::vector<std::size_t> affinity = {}, bool strict = false)
        : pool_(std::vector<process::ProcessSpec>(count, std::move(spec))), body_(std::move(body)), exits_(count), cgroup_(std::move(cgroup)), affinity_(std::move(affinity)), strict_(strict) {}
    Status start() override {
        if (!cgroup_.specified() && affinity_.empty()) {
            std::vector<std::size_t> inherited;
            auto observed = native_affinity({}, false, inherited);
            if (!observed) return observed;
            members_.assign(exits_.size(), inherited);
            auto status = pool_.start_impl(&body_, nullptr);
            started_ = bool(status);
            return process_start_status(status);
        }
        process::detail::BodyCgroup gate;
        auto prepared = cgroup_.specified() ? CgroupAccess::prepare(cgroup_, gate, exits_.size()) : process_start_status(gate.prepare_affinity(exits_.size()));
        if (!prepared) return prepared;
        gate.configure_affinity(affinity_, strict_);
        auto status = pool_.start_impl(&body_, &gate);
        if (status) members_ = gate.take_affinity();
        started_ = bool(status);
        return process_start_status(status);
    }
    AffinityMembers take_affinity() noexcept { return std::move(members_); }
    Status stop() override {
        std::scoped_lock lock(pool_.lifecycle_mutex_);
        return process_stop_status(pool_.shutdown_locked(&exits_));
    }
    [[nodiscard]] bool running() const noexcept {
        std::scoped_lock lock(pool_.lifecycle_mutex_);
        if (!pool_.active_) return false;
        for (const auto& worker : pool_.workers_)
            if (worker->state() == process::State::running) return true;
        return false;
    }
    [[nodiscard]] std::optional<Status> body_result() const noexcept {
        std::scoped_lock lock(pool_.lifecycle_mutex_);
        if (!started_) return std::nullopt;
        Status result;
        for (std::size_t i = 0; i < exits_.size(); ++i) {
            auto exit = i < pool_.workers_.size() ? pool_.workers_[i]->exit() : exits_[i];
            if (!exit) return std::nullopt;
            const auto outcome = process_body_status(*exit);
            // Failure takes precedence over cancellation, independent of slot order.
            if (outcome.code == ErrorCode::task_failed || (result && !outcome)) result = outcome;
        }
        return result;
    }
private:
    process::ProcessPool pool_;
    std::function<void()> body_;
    std::vector<std::optional<process::ProcessExit>> exits_;
    bool started_{};
    CgroupHandle cgroup_;
    std::vector<std::size_t> affinity_;
    bool strict_{};
    AffinityMembers members_;
};
class ProcessFactory final : public ExecutionFactory {
public:
    Status validate(const ContextSpec& spec) override {
        if ((spec.placement != Placement::child &&
             !(spec.placement == Placement::process_group && spec.executable.empty())) ||
            (spec.isolation != IsolationRequirement::none && !spec.cgroup.specified()) || spec.lanes != 1 ||
            spec.thread_type != ThreadType::pooled || spec.timeout.thread.task.specified() ||
            spec.timeout.process.startup.specified() || spec.timeout.process.request.specified())
            return {ErrorCode::unsupported_feature, Phase::configuration};
        const auto& t = spec.timeout.process;
        if (!t.shutdown.valid() || !t.termination.valid() || !t.reap.valid() ||
            Workers::detail::timeout_milliseconds(t.termination, ProcessTimeoutOptions::default_termination) > std::chrono::hours(1) ||
            Workers::detail::timeout_milliseconds(t.reap, ProcessTimeoutOptions::default_reap) > std::chrono::hours(1))
            return {ErrorCode::invalid_configuration, Phase::configuration};
        return {};
    }
    lease_provision_t provision(const ContextSpec& spec) override {
        process::ProcessSpec program;
        program.executable = spec.executable;
        program.arguments = spec.arguments;
        program.timeout = spec.timeout;
        return std::unique_ptr<ExecutionLease>(std::make_unique<ProcessLease>(std::move(program), std::function<void()>{}, spec.cgroup, spec.affinity, spec.strict_affinity));
    }
};
} // namespace Workers::execution::detail
