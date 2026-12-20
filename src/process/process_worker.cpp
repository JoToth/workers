#include "../runtime/callback_reservation.hpp"
#include <Workers/process/cooperative_process_worker.hpp>
#include "protocol.hpp"
#include "body_launch.hpp"
#include "body_cgroup.hpp"
#include "policy_launch.hpp"
#include "pending_completion.hpp"
#include <cerrno>
#include <chrono>
#include <cstring>
#include <poll.h>
#include <spawn.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#include <thread>
#include <semaphore>
#include <fcntl.h>
#include <algorithm>

extern char** environ;
namespace Workers::process {
namespace {
using Clock = std::chrono::steady_clock;
// Negative PID sentinel: waitpid confirmed that the runtime no longer owns
// this child. Never signal that numeric identity again or invent an exit.
constexpr int child_ownership_lost = -2;
// Default status-collection budget for legacy and emergency paths.
constexpr auto automatic_reap_budget = ProcessTimeoutOptions::default_reap;
// An explicitly disabled time budget has no deadline. Keep arithmetic
// representable even for legacy millisecond values larger than clock ticks.
Clock::time_point deadline_after(std::chrono::milliseconds budget) noexcept {
    const auto now = Clock::now();
    if (budget.count() == 0 || budget >= std::chrono::duration_cast<std::chrono::milliseconds>(Clock::time_point::max() - now))
        return Clock::time_point::max();
    if (budget.count() < 0) return now;
    return now + budget;
}
bool valid_budget(Workers::timeout configured, std::chrono::milliseconds effective) noexcept {
    return configured.valid() && (configured.specified() ? effective.count() >= 0 : effective.count() > 0);
}
std::optional<std::chrono::milliseconds> configured_reap(const ProcessSpec& spec) noexcept {
    const auto budget = Workers::detail::timeout_milliseconds(spec.timeout.process.reap, automatic_reap_budget);
    if (budget.count() == 0) return std::nullopt;
    return budget;
}
Status ownership_loss_status() { return {ErrorCode::termination_failed,"owned child status unavailable (ECHILD)"}; }
void close_if_open(int fd) noexcept { if (fd >= 0) ::close(fd); }
// Reserve one maximum-sized payload per direction for each admitted call.
// This is an admission budget, not a total process memory limit.
constexpr std::size_t payload_budget_per_direction = 64u * 1024u * 1024u;
constexpr std::size_t max_admitted_requests = 64;

// Precondition: start() has validated a nonzero frame size. Explicitly larger
// frames retain one slot; the configured frame limit itself is unchanged.
constexpr std::size_t request_admission_capacity(std::size_t max_frame_size) noexcept {
    return std::clamp(payload_budget_per_direction / max_frame_size,
                      std::size_t{1}, max_admitted_requests);
}

static_assert(request_admission_capacity(1) == 64);
static_assert(request_admission_capacity(payload_budget_per_direction / 64) == 64);
static_assert(request_admission_capacity(payload_budget_per_direction / 2) == 2);
static_assert(request_admission_capacity(payload_budget_per_direction) == 1);
static_assert(request_admission_capacity(payload_budget_per_direction + 1) == 1);

// Each configured slot reserves one maximum frame in both directions. Unlike
// the legacy policy, a budget smaller than one frame cannot admit a request.
constexpr std::size_t configured_admission_capacity(std::size_t max_frame_size,
                                                    const IpcLimits& limits) noexcept {
    if (max_frame_size == 0) return 0;
    const auto outbound_slots = limits.max_queued_outbound_bytes / max_frame_size;
    const auto inbound_slots = limits.max_queued_inbound_bytes / max_frame_size;
    return std::min({limits.max_in_flight_requests, outbound_slots, inbound_slots});
}

static_assert(configured_admission_capacity(0, IpcLimits{}) == 0);
static_assert(configured_admission_capacity(8, IpcLimits{24, 40, 2, 4096}) == 2);
static_assert(configured_admission_capacity(8, IpcLimits{23, 40, 8, 4096}) == 2);
static_assert(configured_admission_capacity(8, IpcLimits{40, 23, 8, 4096}) == 2);
static_assert(configured_admission_capacity(8, IpcLimits{7, 40, 8, 4096}) == 0);
static_assert(configured_admission_capacity(8, IpcLimits{40, 7, 8, 4096}) == 0);
static_assert(configured_admission_capacity(8, IpcLimits{40, 40, 0, 4096}) == 0);
static_assert(configured_admission_capacity(8, IpcLimits{8, 8, 1, 4096}) == 1);
} // namespace
ProcessWorker::ProcessWorker(ProcessSpec spec) : spec_(std::move(spec)) {
    const auto& limits = spec_.timeout.process;
    spec_.startup_timeout = Workers::detail::timeout_milliseconds(limits.startup, spec_.startup_timeout);
    spec_.request_timeout = Workers::detail::timeout_milliseconds(limits.request, spec_.request_timeout);
    spec_.shutdown_timeout = Workers::detail::timeout_milliseconds(limits.shutdown, spec_.shutdown_timeout);
}
ProcessWorker::~ProcessWorker() noexcept {
    {
        std::scoped_lock lock(mutex_);
        (void)stop_locked(false);
        // Destruction cannot return a retryable failure or silently abandon
        // an owned child. Retry synchronous cleanup until ownership resolves.
        // Persistent OS failure can delay destruction indefinitely; back off
        // between failed attempts rather than spinning. ECHILD and observed
        // terminal statuses must never be signalled again.
        while (pid_ > 0) {
            (void)stop_locked_until(false, Clock::now(), {}, std::nullopt);
            if (pid_ > 0) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }
    join_receiver();
}
namespace {
constexpr unsigned lifecycle_state_mask = 0xff;
constexpr unsigned cause_shift = 8;
static_assert(static_cast<unsigned>(State::failed) <= lifecycle_state_mask);
static_assert(static_cast<unsigned>(RestartCause::unknown) <= lifecycle_state_mask);
}
State ProcessWorker::state_locked() const noexcept {
    return static_cast<State>(static_cast<unsigned>(state_) & lifecycle_state_mask);
}
void ProcessWorker::set_state_locked(State state) const noexcept {
    state_ = static_cast<State>((static_cast<unsigned>(state_) & ~lifecycle_state_mask) | static_cast<unsigned>(state));
}
RestartCause ProcessWorker::cause_locked() const noexcept {
    return static_cast<RestartCause>(static_cast<unsigned>(state_) >> cause_shift);
}
void ProcessWorker::set_cause_locked(RestartCause cause) const noexcept {
    state_ = static_cast<State>(static_cast<unsigned>(state_locked()) | (static_cast<unsigned>(cause) << cause_shift));
}
State ProcessWorker::state() const noexcept { std::scoped_lock lock(mutex_); observe_exit_locked(); return state_locked(); }
RestartCause ProcessWorker::restart_cause() const noexcept {
    std::scoped_lock lock(mutex_);
    observe_exit_locked();
    const auto recorded = cause_locked();
    if (recorded != RestartCause::none) return recorded;
    if (pid_ == child_ownership_lost) return RestartCause::unknown;
    if (!exit_) return RestartCause::none;
    if (exit_->kind == ExitKind::terminated_by_parent) return RestartCause::parent_requested_termination;
    return exit_->kind == ExitKind::exited && exit_->exit_code == 0 ? RestartCause::clean_exit : RestartCause::crash;
}
std::optional<ProcessExit> ProcessWorker::exit() const noexcept { std::scoped_lock lock(mutex_); observe_exit_locked(); return exit_; }
void ProcessWorker::close_channel_locked() const noexcept {
    if (fd_ < 0) return;
    // shutdown wakes a concurrent recv(), but close() must not race with recv()
    // or send() on the same descriptor. A live receiver keeps the descriptor
    // reserved until join_receiver() has finished (and writers have drained).
    (void)::shutdown(fd_, SHUT_RDWR);
    if (receiver_.joinable()) retired_fd_ = fd_;
    else close_if_open(fd_); // startup failure, before the receiver exists
    fd_ = -1;
}
void ProcessWorker::observe_exit_locked() const noexcept { (void)try_observe_exit_locked(); }
bool ProcessWorker::try_observe_exit_locked() const noexcept {
    if (pid_ < 0) return true;
    int status=0;
    pid_t result;
    // Bound interruption retries while holding the lifecycle mutex. A later
    // observation can retry; lack of evidence must not imply child death.
    unsigned attempts=0;
    do { result=::waitpid(pid_, &status, WNOHANG); }
    while (result<0 && errno==EINTR && ++attempts<8);
    if (result != pid_) {
        if (result == 0) return true;
        if (result != -1 || errno != ECHILD) return false;
        pid_=child_ownership_lost;
        set_state_locked(State::failed);
        close_channel_locked();
        const_cast<ProcessWorker*>(this)->fail_pending_locked(ownership_loss_status());
        return true;
    }
    // A nonterminal wait status (e.g. a stopped child) is not a reap.
    if (!WIFEXITED(status) && !WIFSIGNALED(status)) return true;
    pid_=-1;
    if (WIFEXITED(status)) { exit_ = ProcessExit{ExitKind::exited, WEXITSTATUS(status), std::nullopt}; set_state_locked(State::exited); }
    else { exit_ = ProcessExit{ExitKind::signaled, std::nullopt, WTERMSIG(status)}; set_state_locked(State::crashed); }
    close_channel_locked();
    const_cast<ProcessWorker*>(this)->fail_pending_locked({ErrorCode::worker_exited,"child exited"});
    return true;
}
// Only the internal body lease can call this on an unpublished, new worker.
// No message channel, program image, callback under a parent lock or child
// re-entry into the inherited process-ownership record.
Status ProcessWorker::start_body(const std::function<void()>& body, detail::BodyCgroup* cgroup) {
    if (!detail::single_threaded_body_parent())
        return {ErrorCode::unsupported_feature, "process body requires a single-threaded parent"};
    {
        std::scoped_lock lock(mutex_);
        if (state_locked() != State::created || !body || spec_.legacy_request_reply ||
            !spec_.executable.empty() || !valid_budget(spec_.timeout.process.shutdown, spec_.shutdown_timeout))
            return {ErrorCode::invalid_configuration, "invalid process body specification"};
        struct sigaction disposition{};
        if (::sigaction(SIGCHLD, nullptr, &disposition) != 0)
            return {ErrorCode::spawn_failed, "unable to inspect SIGCHLD disposition"};
        if (disposition.sa_handler == SIG_IGN || (disposition.sa_flags & SA_NOCLDWAIT))
            return {ErrorCode::invalid_configuration, "automatic child reaping is incompatible with owned process workers"};
        set_state_locked(State::starting);
        set_cause_locked(RestartCause::startup_failure);
    }
    const auto child = ::fork();
    if (child == 0) {
        if (cgroup && !cgroup->await_release()) ::_exit(1);
        // Match the existing process runtime's deny-by-default unrelated
        // descriptor inheritance. No inherited parent IPC endpoint is needed.
        ::closefrom(3);
        try { body(); ::_exit(0); }
        catch (...) { ::_exit(1); }
    }
    const auto failure = errno;
    std::scoped_lock lock(mutex_);
    if (child < 0) {
        set_state_locked(State::failed);
        return {ErrorCode::spawn_failed, std::strerror(failure)};
    }
    pid_ = static_cast<int>(child);
    if (cgroup) {
        auto status = cgroup->attach(child);
        if (!status) { set_state_locked(State::failed); return status; }
    }
    set_state_locked(State::running);
    set_cause_locked(RestartCause::none);
    return {};
}
// Built-in executable path: only async-signal-safe operations in the child.
Status ProcessWorker::start_executable(detail::BodyCgroup& gate) {
    std::scoped_lock delivery_lock(delivery_mutex_);
    std::scoped_lock lock(mutex_);
    if (state_locked() != State::created || spec_.legacy_request_reply || spec_.executable.empty() ||
        !spec_.environment.empty() || spec_.working_directory ||
        spec_.stdin_policy != StdioPolicy::inherit || spec_.stdout_policy != StdioPolicy::inherit ||
        spec_.stderr_policy != StdioPolicy::inherit ||
        spec_.executable.native().find('\0') != std::string::npos ||
        std::any_of(spec_.arguments.begin(), spec_.arguments.end(), [](const auto& a) { return a.find('\0') != std::string::npos; }))
        return {ErrorCode::invalid_configuration, "invalid gated executable specification"};
    struct sigaction disposition{};
    if (::sigaction(SIGCHLD, nullptr, &disposition) != 0 || disposition.sa_handler == SIG_IGN ||
        (disposition.sa_flags & SA_NOCLDWAIT))
        return {ErrorCode::invalid_configuration, "incompatible SIGCHLD disposition"};
    std::string executable = spec_.executable.string();
    std::vector<char*> argv{executable.data()};
    for (auto& arg : spec_.arguments) argv.push_back(arg.data());
    argv.push_back(nullptr);
    auto* const program = executable.c_str();
    auto* const args = argv.data();
    auto* const environment = environ;
    struct Pipe {
        int read{-1}, write{-1};
        ~Pipe() { close_if_open(read); close_if_open(write); }
    } error_pipe;
    int pair[2];
    if (::pipe2(pair, O_CLOEXEC) != 0) return {ErrorCode::spawn_failed, "cannot create exec status pipe"};
    error_pipe.read = pair[0]; error_pipe.write = pair[1];
    if (error_pipe.write < 3) {
        const int moved = ::fcntl(error_pipe.write, F_DUPFD_CLOEXEC, 3);
        if (moved < 0) return {ErrorCode::spawn_failed, "cannot relocate exec status pipe"};
        ::close(error_pipe.write); error_pipe.write = moved;
    }
    sigset_t all, previous;
    ::sigfillset(&all);
    if (::pthread_sigmask(SIG_SETMASK, &all, &previous) != 0)
        return {ErrorCode::spawn_failed, "cannot block signals for gated exec"};
    set_state_locked(State::starting);
    set_cause_locked(RestartCause::startup_failure);
    const pid_t child = ::_Fork();
    const int fork_error = errno;
    if (child == 0) {
        ::close(error_pipe.read);
        int report = error_pipe.write;
        const auto fail = [&report](int code) noexcept {
            ssize_t n;
            do { n = ::write(report, &code, sizeof(code)); } while (n < 0 && errno == EINTR);
            ::_exit(127);
        };
        if (!gate.await_exec_release()) fail(ECANCELED);
        for (int signal = 1; signal < NSIG; ++signal) {
            struct sigaction action{};
            if (::sigaction(signal, nullptr, &action) != 0) continue;
            if (action.sa_handler == SIG_DFL || action.sa_handler == SIG_IGN) continue;
            action.sa_handler = SIG_DFL;
            if (::sigaction(signal, &action, nullptr) != 0) fail(errno);
        }
        if (report != 3) {
            if (::dup3(report, 3, O_CLOEXEC) < 0) fail(errno);
            report = 3;
        }
        if (::close_range(4, ~0U, 0) != 0) fail(errno);
        if (::sigprocmask(SIG_SETMASK, &previous, nullptr) != 0) fail(errno);
        ::execve(program, args, environment);
        fail(errno);
    }
    const int restored = ::pthread_sigmask(SIG_SETMASK, &previous, nullptr);
    ::close(error_pipe.write); error_pipe.write = -1;
    if (child < 0) { set_state_locked(State::failed); return {ErrorCode::spawn_failed, std::strerror(fork_error)}; }
    pid_ = static_cast<int>(child);
    const auto reject = [this, &gate](Status status) {
        gate.cancel();
        // Startup rejection is not a graceful-shutdown timeout. Retire the
        // gated child with the existing hard cleanup path; unresolved ownership
        // stays in this worker for the Runtime's cleanup retry.
        const auto cleanup = stop_locked_until(false, Clock::now(), {}, configured_reap(spec_));
        set_state_locked(State::failed);
        return cleanup ? std::move(status) : cleanup;
    };
    if (restored != 0) return reject({ErrorCode::spawn_failed, "cannot restore parent signal mask"});
    if (auto status = gate.attach(child); !status) return reject(std::move(status));
    if (auto status = gate.release(); !status) return reject(std::move(status));
    const auto deadline = deadline_after(spec_.startup_timeout);
    Status exec_status;
    while (exec_status) {
        const auto now = Clock::now();
        if (now >= deadline) return reject({ErrorCode::startup_timeout, "exec status timed out"});
        const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(deadline - now);
        pollfd event{error_pipe.read, POLLIN, 0};
        const int ready = ::poll(&event, 1, static_cast<int>(std::min<long long>(remaining.count(), INT_MAX)));
        if (ready < 0 && errno == EINTR) continue;
        if (ready < 0) return reject({ErrorCode::spawn_failed, "exec status poll failed"});
        if (ready == 0) continue;
        int failure{};
        const auto n = ::read(error_pipe.read, &failure, sizeof(failure));
        if (n < 0 && errno == EINTR) continue;
        if (n == 0) break; // CLOEXEC, not an application handshake.
        exec_status = {ErrorCode::spawn_failed, n == sizeof(failure) ? std::strerror(failure) : "invalid exec status"};
    }
    if (!exec_status) return reject(std::move(exec_status));
    set_state_locked(State::running);
    set_cause_locked(RestartCause::none);
    return {};
}
Status ProcessWorker::start() {
    return start_with_limits(4096, 1);
}
Status ProcessWorker::start_with_limits(std::size_t handshake_limit, std::size_t capacity) {
    return start_with_limits(handshake_limit, capacity, false);
}
Status ProcessWorker::start_with_limits(std::size_t handshake_limit, std::size_t capacity, bool require_cooperative) {
    return start_with_policy_limits(handshake_limit, capacity, require_cooperative, nullptr, nullptr);
}
Status ProcessWorker::start_with_policy_limits(std::size_t handshake_limit, std::size_t capacity, bool require_cooperative,
                                               const ProcessPolicy* policy, const std::filesystem::path* launcher) {
    // Serialize startup with the entire public shutdown, including receiver
    // join and retired descriptor cleanup. Keep the delivery -> state order.
    std::scoped_lock delivery_lock(delivery_mutex_);
    std::scoped_lock lock(mutex_);
    if (state_locked() != State::created) return {ErrorCode::invalid_configuration, "start only allowed once"};
    set_cause_locked(RestartCause::startup_failure);
    if (capacity == 0 || handshake_limit == 0 || handshake_limit > UINT32_MAX || spec_.executable.empty() || spec_.max_frame_size == 0 || spec_.max_frame_size > UINT32_MAX || !valid_budget(spec_.timeout.process.startup, spec_.startup_timeout) ||
        !valid_budget(spec_.timeout.process.request, spec_.request_timeout) ||
        !valid_budget(spec_.timeout.process.shutdown, spec_.shutdown_timeout) ||
        spec_.timeout.thread.task.specified() || spec_.timeout.transport.specified() ||
        !spec_.timeout.process.termination.valid() || !spec_.timeout.process.reap.valid() ||
        Workers::detail::timeout_milliseconds(spec_.timeout.process.termination, ProcessTimeoutOptions::default_termination) > std::chrono::hours(1) ||
        Workers::detail::timeout_milliseconds(spec_.timeout.process.reap, automatic_reap_budget) > std::chrono::hours(1)) {
        set_state_locked(State::failed);
        return {ErrorCode::invalid_configuration, "invalid process specification"};
    }
    if (!spec_.legacy_request_reply && (policy || require_cooperative)) {
        set_state_locked(State::failed);
        return {ErrorCode::unsupported_feature, "legacy IPC policy wrapper requires explicit request/reply opt-in"};
    }
    // Reject length-aware strings that POSIX would silently truncate.
    if (spec_.executable.native().find('\0') != std::string::npos ||
        (spec_.working_directory && spec_.working_directory->native().find('\0') != std::string::npos) ||
        std::any_of(spec_.arguments.begin(), spec_.arguments.end(),
                    [](const std::string& arg) { return arg.find('\0') != std::string::npos; })) {
        set_state_locked(State::failed);
        return {ErrorCode::invalid_configuration, "embedded NUL in process specification"};
    }
    for (const auto& entry : spec_.environment) {
        const auto equal = entry.find('=');
        if (equal == std::string::npos || equal == 0 || entry.find('\0') != std::string::npos) {
            set_state_locked(State::failed);
            return {ErrorCode::invalid_configuration,"invalid environment entry"};
        }
    }
    detail::Frame launch_configuration{};
    if (policy) {
        try {
            if (auto prepared = detail::prepare_policy_launch(spec_, *policy, *launcher, launch_configuration); !prepared) {
                set_state_locked(State::failed);
                return prepared;
            }
        } catch (...) {
            set_state_locked(State::failed);
            return {ErrorCode::resource_limit, {}};
        }
    }
    // Owned children must remain waitable. Inspect, but never modify, the
    // application's process-wide SIGCHLD disposition. The caller must keep
    // this compatible and must not reap our children throughout their lifetime.
    struct sigaction child_disposition{};
    if (::sigaction(SIGCHLD, nullptr, &child_disposition) != 0) {
        set_state_locked(State::failed);
        return {ErrorCode::spawn_failed,"unable to inspect SIGCHLD disposition"};
    }
    if (child_disposition.sa_handler == SIG_IGN || (child_disposition.sa_flags & SA_NOCLDWAIT)) {
        set_state_locked(State::failed);
        return {ErrorCode::invalid_configuration,"automatic child reaping is incompatible with owned process workers"};
    }
    set_state_locked(State::starting);
    int sockets[2]{-1,-1};
    if (spec_.legacy_request_reply && ::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets) != 0) { set_state_locked(State::failed); return {ErrorCode::spawn_failed, std::strerror(errno)}; }
    posix_spawn_file_actions_t actions;
    if (const int rc=::posix_spawn_file_actions_init(&actions); rc != 0) { close_if_open(sockets[0]); close_if_open(sockets[1]); set_state_locked(State::failed); return {ErrorCode::spawn_failed, std::strerror(rc)}; }
    // Legacy opt-in maps its channel to descriptor 3 before closing >= 4.
    // Ordinary execution closes every descriptor >= 3 before exec.
    // In particular, closefrom is necessary because arbitrary parent descriptors
    // may have FD_CLOEXEC explicitly disabled. A plain posix_spawn does not
    // provide deny-by-default inheritance by itself.
    constexpr int child_fd = 3;
    int rc = 0;
    if (spec_.legacy_request_reply) {
        rc = ::posix_spawn_file_actions_adddup2(&actions, sockets[1], child_fd);
        if (rc == 0 && sockets[0] < child_fd && sockets[0] != sockets[1])
            rc = ::posix_spawn_file_actions_addclose(&actions, sockets[0]);
        if (rc == 0 && sockets[1] < child_fd)
            rc = ::posix_spawn_file_actions_addclose(&actions, sockets[1]);
    }
    if (rc == 0)
        rc = ::posix_spawn_file_actions_addclosefrom_np(&actions, spec_.legacy_request_reply ? child_fd + 1 : child_fd);
    // File actions operate in order; open /dev/null directly onto selected fds.
    // Do this after mapping fd 3, so low-numbered socket fds cannot be lost.
    const StdioPolicy policies[]{spec_.stdin_policy,spec_.stdout_policy,spec_.stderr_policy};
    for (int i=0; i<3 && rc==0; ++i) {
        if (policies[i] == StdioPolicy::null_device)
            rc = ::posix_spawn_file_actions_addopen(&actions,i,"/dev/null",i==0 ? O_RDONLY : O_WRONLY,0);
        else if (policies[i] != StdioPolicy::inherit)
            rc = EINVAL;
    }
    if (rc == 0 && spec_.working_directory)
        rc = ::posix_spawn_file_actions_addchdir_np(&actions,spec_.working_directory->c_str());
    if (rc != 0) { ::posix_spawn_file_actions_destroy(&actions); close_if_open(sockets[0]); close_if_open(sockets[1]); set_state_locked(State::failed); return {ErrorCode::spawn_failed, std::strerror(rc)}; }
    pid_t child=-1;
    try {
        const std::string executable=policy ? launcher->string() : spec_.executable.string();
        std::vector<std::string> argv_storage{executable};
        if (!policy) argv_storage.insert(argv_storage.end(), spec_.arguments.begin(), spec_.arguments.end());
        std::vector<char*> argv;
        for (auto& s : argv_storage) argv.push_back(s.data());
        argv.push_back(nullptr);
        std::vector<char*> envp;
        if (policy) envp.push_back(nullptr); // never expose the target environment to the launcher loader
        else if (!spec_.environment.empty()) {
            for (auto& entry : spec_.environment) envp.push_back(entry.data());
            envp.push_back(nullptr);
        }
        rc=::posix_spawn(&child, executable.c_str(), &actions, nullptr, argv.data(), envp.empty() ? environ : envp.data());
    } catch (...) {
        ::posix_spawn_file_actions_destroy(&actions);
        close_if_open(sockets[0]); close_if_open(sockets[1]);
        set_state_locked(State::failed);
        throw;
    }
    ::posix_spawn_file_actions_destroy(&actions);
    close_if_open(sockets[1]);
    if (rc != 0) { close_if_open(sockets[0]); set_state_locked(State::failed); return {ErrorCode::spawn_failed, std::strerror(rc)}; }
    fd_=sockets[0]; pid_=static_cast<int>(child);
    // A failed startup has no published receiver or admitted requests. Close
    // IPC before collection, then retain ownership until a terminal status
    // (or a diagnosed ECHILD) resolves it. The READY deadline is not a total
    // cleanup deadline; this follows the destructor's synchronous policy.
    const auto rollback_start = [this](Status failure) {
        close_channel_locked();
        (void)stop_locked(false);
        while (pid_ > 0) {
            (void)stop_locked_until(false, Clock::now(), {}, std::nullopt);
            if (pid_ > 0) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        set_state_locked(State::failed);
        return pid_ == child_ownership_lost ? ownership_loss_status() : std::move(failure);
    };
    Status result;
    try {
        const auto deadline = deadline_after(spec_.startup_timeout);
        if (policy) {
            result = detail::write_frame(fd_, launch_configuration, deadline);
            detail::Frame setup{};
            if (result) result = detail::read_frame(fd_, setup, 1, deadline);
            if (!result) {
                if (result.code == ErrorCode::request_timeout) result = {ErrorCode::startup_timeout, "policy launcher setup timed out"};
                else result = {ErrorCode::spawn_failed, "policy launcher setup failed"};
            } else if (setup.type != detail::Type::response || setup.id != 0 || !setup.payload.empty()) {
                result = {ErrorCode::spawn_failed, "policy launcher rejected configuration or setup"};
            }
        }
        detail::Frame ready{};
        if (result && spec_.legacy_request_reply) {
            result=detail::read_frame(fd_, ready, handshake_limit, deadline);
            const bool ready_payload_ok = require_cooperative
                ? ready.payload.size() == 1 && ready.payload.front() == detail::cooperative_ready
                : ready.payload.empty();
            if (!result || ready.type != detail::Type::ready || ready.id != 0 || !ready_payload_ok) {
                const bool timed_out=result.code==ErrorCode::request_timeout;
                if (result && ready.type != detail::Type::ready) result={ErrorCode::handshake_failed, "expected READY frame"};
                else if (result) result={ErrorCode::handshake_failed, "malformed READY frame"};
                else if (timed_out) result={ErrorCode::startup_timeout, "READY handshake timed out"};
                else result={ErrorCode::handshake_failed, result.diagnostic};
            }
        }
    } catch (...) {
        // A post-spawn exception must take the same cleanup path. Do not
        // allocate a new diagnostic while handling allocation failure.
        result={ErrorCode::resource_limit, {}};
    }
    if (!result) return rollback_start(std::move(result));
    set_state_locked(State::running);
    // The legacy receiver owns the observer's lifetime; ordinary execution
    // uses only an owned observer. No thread is detached.
    // A nonblocking lock attempt also permits rollback under the startup
    // lock if construction of the receiver thread fails.
    struct Observer {
        static void run(std::stop_token stop, ProcessWorker* worker) noexcept {
            // Stop registration precedes the timed wait. A stop request before
            // registration also releases the semaphore, without a missed wakeup.
            std::binary_semaphore wake{0};
            std::stop_callback wake_on_stop(stop, [&wake]() noexcept { wake.release(); });
            while (!stop.stop_requested()) {
                if (wake.try_acquire_for(std::chrono::milliseconds(50)) || stop.stop_requested()) return;
                std::unique_lock lock(worker->mutex_, std::try_to_lock);
                if (!lock.owns_lock()) continue;
                if (worker->state_locked() != State::running) return;
                worker->observe_exit_locked();
            }
        }
    };
    try {
        if (spec_.legacy_request_reply) {
            std::jthread observer(&Observer::run, this);
            receiver_ = std::thread([this, observer=std::move(observer)]() mutable {
                receive_loop();
                observer.request_stop();
            });
        } else {
            // Lifecycle observation only; no receiver, socket or application protocol.
            receiver_ = std::thread(&Observer::run, std::stop_token{}, this);
        }
    }
    catch (...) { return rollback_start({ErrorCode::resource_limit,"unable to start process observation"}); }
    set_cause_locked(RestartCause::none);
    return {};
}
void ProcessWorker::fail_pending_locked(Status status) noexcept {
    // A caller that already returned a timeout has no completion to publish.
    std::erase_if(pending_, [](const auto& entry) { return entry.second->awaiting_late_response; });
    for (auto& [id, pending] : pending_) {
        if (!pending->done) {
            pending->response = {status, id, {}};
            pending->done = true;
            pending->cv.notify_one();
        }
    }
}
void ProcessWorker::join_receiver() noexcept {
    if (receiver_.joinable()) {
        if (receiver_.get_id() == std::this_thread::get_id()) return;
        receiver_.join();
    }
    // Writers acquire write_mutex_ before mutex_. Use the same ordering here;
    // joining the receiver alone does not guarantee that a request's send()
    // has returned.
    std::scoped_lock write_lock(write_mutex_);
    std::scoped_lock state_lock(mutex_);
    close_if_open(retired_fd_);
    retired_fd_ = -1;
}
void ProcessWorker::receive_loop() noexcept {
    struct Observation {
        ProcessWorker& worker;
        Clock::time_point next;
    } observation{*this, Clock::now() + std::chrono::milliseconds(50)};
    for (;;) {
        int fd;
        {
            std::scoped_lock lock(mutex_);
            if (state_locked() != State::running || fd_ < 0) return;
            fd = fd_;
        }
        detail::Frame inbound{};
        // A single reader owns the stream; timeout must not discard a partial
        // frame and subsequently parse its remaining bytes as another header.
        const auto result = detail::read_frame(fd, inbound, spec_.max_frame_size,
                                                Clock::now() + std::chrono::hours(24),
                                                [](void* context) noexcept {
                                                    auto& probe = *static_cast<Observation*>(context);
                                                    const auto now = Clock::now();
                                                    if (now < probe.next) return true;
                                                    probe.next = now + std::chrono::milliseconds(50);
                                                    std::scoped_lock lock(probe.worker.mutex_);
                                                    return probe.worker.state_locked() == State::running;
                                                }, &observation);
        std::unique_lock lock(mutex_);
        if (state_locked() != State::running) return;
        // A confirmed framing error is distinct from the signal used to retire
        // that child. Preserve evidence even if it exits during collection.
        const bool violation = result ? inbound.type != detail::Type::response
            : result.code == ErrorCode::protocol_error ||
              (result.code == ErrorCode::resource_limit && result.diagnostic == detail::oversized_frame_diagnostic);
        if (violation && cause_locked() == RestartCause::none) set_cause_locked(RestartCause::protocol_violation);
        if (!result) {
            // EOF can precede waitpid's observable child-exit notification.
            // Give the kernel a short opportunity to publish the exit before
            // classifying it as a broken transport and killing the child.
            for (int attempt = 0; attempt < 20; ++attempt) {
                observe_exit_locked();
                if (state_locked() != State::running) return;
                lock.unlock();
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                lock.lock();
                if (state_locked() != State::running) return;
            }
        }
        if (!result || inbound.type != detail::Type::response) {
            fail_pending_locked(result ? Status{ErrorCode::protocol_error,"unexpected frame type"} : result);
            (void)stop_locked(false, RestartCause::transport_failure);
            return;
        }
        auto it = pending_.find(inbound.id);
        if (it != pending_.end() && it->second->awaiting_late_response) {
            // Exactly one late reply is consumed; a duplicate remains a protocol error.
            pending_.erase(it);
            continue;
        }
        if (it != pending_.end() && it->second->cooperative_cancelled && !it->second->cooperative_reply_seen) {
            // Caller may still own the outbound/control-frame reservation.
            it->second->cooperative_reply_seen = true;
            continue;
        }
        if (it == pending_.end() ||
            !detail::complete_pending_once(*it->second, {{},inbound.id,std::move(inbound.payload)})) {
            fail_pending_locked({ErrorCode::protocol_error,"unexpected response id"});
            set_cause_locked(RestartCause::protocol_violation);
            (void)stop_locked(false);
            return;
        }
    }
}
Response ProcessWorker::request(std::span<const std::byte> payload) {
    return request_with_capacity(payload, spec_.max_frame_size == 0 ? 0 : request_admission_capacity(spec_.max_frame_size));
}
Response ProcessWorker::request_with_capacity(std::span<const std::byte> payload, std::size_t capacity) {
    return request_with_cancel(payload, capacity, {});
}
Response ProcessWorker::request_with_cancel(std::span<const std::byte> payload, std::size_t capacity, std::stop_token token) {
    return request_with_policy(payload, capacity, token, false);
}
Response ProcessWorker::request_with_policy(std::span<const std::byte> payload, std::size_t capacity, std::stop_token token, bool keep_worker_on_timeout) {
    return request_with_policy(payload, capacity, token, keep_worker_on_timeout, false);
}
Response ProcessWorker::request_with_policy(std::span<const std::byte> payload, std::size_t capacity, std::stop_token token, bool keep_worker_on_timeout, bool cooperative) {
    if (!spec_.legacy_request_reply)
        return {{ErrorCode::unsupported_feature,"process execution has no request/reply adapter"},0,{}};
    std::uint64_t id;
    detail::Frame outbound{detail::Type::request,0,{}};
    std::shared_ptr<Pending> pending;
    const auto deadline = deadline_after(spec_.request_timeout);
    {
        std::scoped_lock lock(mutex_);
        observe_exit_locked();
        if (state_locked() != State::running) return {{ErrorCode::worker_exited,"worker not running"},0,{}};
        if (token.stop_requested()) return {{ErrorCode::request_cancelled,"request cancelled before admission"},0,{}};
        if (payload.size() > spec_.max_frame_size) return {{ErrorCode::resource_limit,"payload exceeds frame limit"},0,{}};
        // While holding mutex_, count every admitted call until its response
        // is collected, including calls waiting for the writer. Refuse before
        // copying payload bytes or assigning a correlation ID.
        if (pending_.size() >= capacity) {
            return {{ErrorCode::resource_limit,"process IPC admission capacity exhausted"},0,{}};
        }
        id = next_id_++;
        // Reserve an ID, but publish no pending reply until preparation succeeds.
        outbound.id = id;
        outbound.payload.assign(payload.begin(),payload.end());
        pending = std::make_shared<Pending>();
        pending_.emplace(id,pending);
    }
    // Register outside mutex_: a previously requested stop invokes the callback
    // synchronously. The callback and receiver compete for the same terminal
    // publication lock. Its destruction must also occur outside mutex_.
    std::stop_callback cancellation(token, [this, &pending, id, cooperative] {
        std::scoped_lock lock(mutex_);
        if (detail::complete_pending_once(*pending, {{ErrorCode::request_cancelled, {}}, id, {}})) {
            if (cooperative) pending->cooperative_cancelled = true;
            else (void)stop_locked(false);
        }
    });
    Status write_status;
    bool write_attempted = false;
    {
        std::scoped_lock write_lock(write_mutex_);
        int fd;
        {
            std::scoped_lock lock(mutex_);
            fd = state_locked() == State::running ? fd_ : -1;
        }
        write_attempted = fd >= 0;
        try {
            write_status = fd >= 0 ? detail::write_frame(fd,outbound,deadline)
                                   : Status{ErrorCode::worker_exited,"worker stopped"};
        } catch (...) {
            // A header or payload prefix may already be visible to the peer.
            // Retire the channel while still excluding other writers.
            std::scoped_lock lock(mutex_);
            ByteBuffer{}.swap(outbound.payload);
            pending_.erase(id);
            (void)stop_locked(false, RestartCause::transport_failure);
            throw;
        }
        if (!write_status) {
            // Do not allow another writer (including SHUTDOWN) to append a
            // frame after a failed, possibly partial transmission.
            std::scoped_lock lock(mutex_);
            if (!pending->done || write_attempted) {
                fail_pending_locked(write_status);
                (void)stop_locked(false, write_status.code == ErrorCode::request_timeout
                    ? RestartCause::parent_requested_termination : RestartCause::transport_failure);
            }
        }
    }
    // Retire the outbound allocation before returning its admission slot.
    ByteBuffer{}.swap(outbound.payload);
    std::unique_lock lock(mutex_);
    if (!pending->done && !pending->cv.wait_until(lock, deadline, [&] { return pending->done; })) {
        if (keep_worker_on_timeout) {
            // Reaching this wait with no terminal result implies a complete write.
            // Keep the reservation until the receiver consumes the late reply.
            pending->done = true;
            pending->awaiting_late_response = true;
            return {{ErrorCode::request_timeout,"request deadline exceeded; worker retained"},id,{}};
        }
        fail_pending_locked({ErrorCode::request_timeout,"request deadline exceeded; worker retired"});
        (void)stop_locked(false);
    }
    if (pending->cooperative_cancelled) {
        lock.unlock();
        send_cooperative_cancel(id, *pending);
        lock.lock();
        if (state_locked() == State::running && !pending->cooperative_reply_seen) {
            pending->awaiting_late_response = true;
            return std::move(pending->response);
        }
    }
    Response result = std::move(pending->response);
    pending_.erase(id);
    return result;
}
void ProcessWorker::send_cooperative_cancel(std::uint64_t id, const Pending& pending) {
    std::scoped_lock write_lock(write_mutex_);
    int fd;
    {
        std::scoped_lock state_lock(mutex_);
        if (state_locked() != State::running || pending.cooperative_reply_seen) return;
        fd = fd_;
    }
    bool sent = false;
    try {
        sent = bool(detail::write_frame(fd, {detail::Type::cancel, id, {}}, deadline_after(spec_.request_timeout)));
    } catch (...) {
        // A partially transmitted control frame invalidates the session.
    }
    if (!sent) {
        std::scoped_lock state_lock(mutex_);
        (void)stop_locked(false, RestartCause::transport_failure);
    }
}
Status ProcessWorker::shutdown() {
    return shutdown_impl(Workers::detail::timeout_milliseconds(spec_.timeout.process.termination, ProcessTimeoutOptions::default_termination), configured_reap(spec_));
}
Status ProcessWorker::shutdown_with_escalation(std::chrono::milliseconds termination_grace) {
    return shutdown_impl(termination_grace, configured_reap(spec_));
}
Status ProcessWorker::shutdown_with_deadlines(std::chrono::milliseconds termination_grace, std::chrono::milliseconds reap_timeout) {
    if (reap_timeout.count() <= 0 || reap_timeout > std::chrono::hours(1))
        return {ErrorCode::invalid_configuration,"invalid reap timeout"};
    return shutdown_impl(termination_grace, reap_timeout);
}
Status ProcessWorker::shutdown_impl(std::chrono::milliseconds termination_grace, std::optional<std::chrono::milliseconds> reap_timeout) {
    if (termination_grace.count() < 0 || termination_grace > std::chrono::hours(1))
        return {ErrorCode::invalid_configuration,"invalid termination grace"};
    if (reap_timeout && (reap_timeout->count() <= 0 || *reap_timeout > std::chrono::hours(1)))
        return {ErrorCode::invalid_configuration,"invalid reap timeout"};
    std::unique_lock delivery_lock(delivery_mutex_);
    if (!Workers::detail::CallbackReservation::drain(delivery_lock, delivery_depth_)) return {ErrorCode::invalid_configuration, "shutdown from direct delivery callback"};
    Status result;
    const auto deadline = deadline_after(spec_.shutdown_timeout);
    {
        std::scoped_lock lock(mutex_);
        if (state_locked() == State::running) {
            // Stop admitting new work before waiting on a possibly busy writer.
            set_state_locked(State::stopping);
            fail_pending_locked({ErrorCode::worker_exited,"worker stopping"});
        }
    }
    {
        std::unique_lock write_lock(write_mutex_, std::defer_lock);
        while (!write_lock.try_lock() && Clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        std::scoped_lock lock(mutex_);
        if (write_lock.owns_lock()) result = stop_locked_until(true, deadline, termination_grace, reap_timeout);
        else {
            // Cannot append SHUTDOWN to an incomplete frame. Retire the channel.
            result = stop_locked_until(false, deadline, {}, reap_timeout);
            if (result) result = {ErrorCode::shutdown_timeout,"writer did not drain before shutdown deadline"};
        }
    }
    join_receiver();
    return result;
}
Status ProcessWorker::stop_locked(bool graceful) noexcept {
    return stop_locked_until(graceful, deadline_after(spec_.shutdown_timeout));
}
Status ProcessWorker::stop_locked(bool graceful, RestartCause cause) noexcept {
    return stop_locked_until(graceful, deadline_after(spec_.shutdown_timeout), {}, automatic_reap_budget, cause);
}
Status ProcessWorker::stop_locked_until(bool graceful, Clock::time_point deadline) noexcept {
    return stop_locked_until(graceful, deadline, {});
}
Status ProcessWorker::stop_locked_until(bool graceful, Clock::time_point deadline, std::chrono::milliseconds termination_grace) noexcept {
    return stop_locked_until(graceful, deadline, termination_grace, automatic_reap_budget);
}
Status ProcessWorker::observation_failure_locked() noexcept {
    set_state_locked(State::failed);
    close_channel_locked();
    const Status failure{ErrorCode::termination_failed,"owned child observation failed; cleanup can be retried"};
    fail_pending_locked(failure);
    return failure;
}
Status ProcessWorker::stop_locked_until(bool graceful, Clock::time_point deadline, std::chrono::milliseconds termination_grace, std::optional<std::chrono::milliseconds> reap_timeout) noexcept {
    return stop_locked_until(graceful, deadline, termination_grace, reap_timeout, RestartCause::parent_requested_termination);
}
Status ProcessWorker::stop_locked_until(bool graceful, Clock::time_point deadline, std::chrono::milliseconds termination_grace,
                                       std::optional<std::chrono::milliseconds> reap_timeout, RestartCause cause) noexcept {
    // Check ownership before attempting a signal, including destructor and
    // emergency cleanup paths. Exclusive reaping is still a caller contract.
    if (!try_observe_exit_locked()) return observation_failure_locked();
    if (pid_ < 0) {
        close_channel_locked(); fail_pending_locked({ErrorCode::worker_exited,"worker stopped"});
        return pid_ == child_ownership_lost ? ownership_loss_status() : Status{};
    }
    if (cause_locked() == RestartCause::none) set_cause_locked(cause);
    fail_pending_locked({ErrorCode::worker_exited,"worker stopping"});
    if (graceful && (state_locked() == State::running || state_locked() == State::stopping)) {
        set_state_locked(State::stopping);
        // For standalone execution, graceful stop is an OS signal, not an app message.
        const bool standalone_term = !spec_.legacy_request_reply && ::kill(pid_, SIGTERM) == 0;
        const auto shutdown_frame = spec_.legacy_request_reply
            ? detail::write_frame(fd_, {detail::Type::shutdown,0,{}}, deadline)
            : (standalone_term ? Status{} : Status{ErrorCode::termination_failed,"unable to signal child"});
        if (deadline == Clock::time_point::max() && !shutdown_frame) {
            // No graceful time limit does not authorize waiting for a command
            // that failed to reach the child. Retire the owned child instead.
            const auto cleanup = stop_locked_until(false, Clock::now(), {}, reap_timeout, cause);
            return cleanup ? shutdown_frame : cleanup;
        }
        while (Clock::now() < deadline) {
            observe_exit_locked();
            if (pid_ < 0) {
                if (pid_ == child_ownership_lost) return ownership_loss_status();
                if (standalone_term && exit_ && exit_->signal == SIGTERM) {
                    exit_->kind = ExitKind::terminated_by_parent;
                    set_state_locked(State::killed);
                }
                return {};
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        if (!try_observe_exit_locked()) return observation_failure_locked();
        if (pid_ < 0) return pid_ == child_ownership_lost ? ownership_loss_status() : Status{ErrorCode::shutdown_timeout,"graceful shutdown timed out"};
        // Explicit extra grace is used only for the ordinary graceful path.
        // Transport failure, hard cancellation and destructor cleanup retain
        // the immediate hard-stop policy.
        if (termination_grace.count() > 0 && ::kill(pid_, SIGTERM) == 0) {
            const auto term_deadline = Clock::now() + termination_grace;
            do {
                observe_exit_locked();
                if (pid_ < 0) {
                    if (pid_ == child_ownership_lost) return ownership_loss_status();
                    if (exit_ && exit_->signal == SIGTERM) {
                        exit_->kind = ExitKind::terminated_by_parent;
                        set_state_locked(State::killed);
                    }
                    return {ErrorCode::shutdown_timeout,"graceful shutdown timed out; child exited during termination grace"};
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            } while (Clock::now() < term_deadline);
        }
    }
    if (!try_observe_exit_locked()) return observation_failure_locked();
    if (pid_ < 0) return pid_ == child_ownership_lost ? ownership_loss_status() : (graceful ? Status{ErrorCode::shutdown_timeout,"graceful shutdown timed out"} : Status{});
    const pid_t child=pid_;
    const bool hard_signal_sent = ::kill(child,SIGKILL) == 0;
    int status=0;
    pid_t result=-1;
    // A refused hard signal does not establish that the child will exit.
    // Observe any available terminal status, but never block on that premise.
    bool reap_expired=false;
    if (hard_signal_sent && reap_timeout) {
        const auto reap_deadline=Clock::now()+*reap_timeout;
        for (;;) {
            result=::waitpid(child,&status,WNOHANG);
            if (result!=0 && !(result<0 && errno==EINTR)) break;
            const auto now=Clock::now();
            if (now>=reap_deadline) { reap_expired=true; break; }
            std::this_thread::sleep_until(std::min(reap_deadline,now+std::chrono::milliseconds(2)));
        }
    } else if (hard_signal_sent) {
        // Final synchronous startup rollback or destruction collection attempt.
        do { result=::waitpid(child,&status,0); } while (result<0 && errno==EINTR);
    } else {
        // A failed signal must never lead to an indefinite wait, even on EINTR.
        result=::waitpid(child,&status,WNOHANG);
    }
    // Only a terminal wait status or ECHILD resolves the ownership record.
    // Other wait errors must not make a subsequent shutdown claim cleanup.
    if (!reap_expired && result<0 && errno==ECHILD) pid_=child_ownership_lost;
    close_channel_locked();
    if (result==child && (WIFEXITED(status) || WIFSIGNALED(status))) {
        pid_=-1;
        // The child can exit between the last observation and signal delivery.
        // Preserve the actual kernel status rather than inventing SIGKILL.
        if (WIFEXITED(status)) {
            exit_=ProcessExit{ExitKind::exited,WEXITSTATUS(status),std::nullopt};
            set_state_locked(State::exited);
        } else {
            const int signal=WTERMSIG(status);
            const bool parent_termination=hard_signal_sent && signal==SIGKILL;
            exit_=ProcessExit{parent_termination ? ExitKind::terminated_by_parent : ExitKind::signaled,std::nullopt,signal};
            set_state_locked(parent_termination ? State::killed : State::crashed);
        }
        return graceful ? Status{ErrorCode::shutdown_timeout,"graceful shutdown timed out"} : Status{};
    }
    set_state_locked(State::failed);
    if (reap_expired) return {ErrorCode::reap_timeout,"owned child reap deadline exceeded"};
    return {ErrorCode::termination_failed,"failed to reap owned child"};
}
ConfiguredProcessWorker::ConfiguredProcessWorker(ProcessSpec spec, IpcLimits limits)
    : capacity_(configured_admission_capacity(spec.max_frame_size, limits)),
      handshake_limit_(limits.max_handshake_size), worker_(std::move(spec)) {}
Status ConfiguredProcessWorker::start() { return worker_.start_with_limits(handshake_limit_, capacity_); }
Response ConfiguredProcessWorker::request(std::span<const std::byte> payload) {
    return worker_.request_with_capacity(payload, capacity_);
}
Response ConfiguredProcessWorker::request_with_timeout_action(std::span<const std::byte> payload, TimeoutAction action) {
    if (action != TimeoutAction::terminate_worker && action != TimeoutAction::keep_worker)
        return {{ErrorCode::invalid_configuration,"unknown timeout action"},0,{}};
    return worker_.request_with_policy(payload, capacity_, {}, action == TimeoutAction::keep_worker);
}
Response ConfiguredProcessWorker::request_with_hard_cancel(std::span<const std::byte> payload, std::stop_token token) {
    return worker_.request_with_cancel(payload, capacity_, token);
}
CooperativeProcessWorker::CooperativeProcessWorker(ProcessSpec spec, IpcLimits limits)
    : capacity_(configured_admission_capacity(spec.max_frame_size, limits)),
      handshake_limit_(limits.max_handshake_size), worker_(std::move(spec)) {}
Status CooperativeProcessWorker::start() { return worker_.start_with_limits(handshake_limit_, capacity_, true); }
Response CooperativeProcessWorker::request(std::span<const std::byte> payload, std::stop_token token) {
    return worker_.request_with_policy(payload, capacity_, token, false, true);
}
PolicyProcessWorker::PolicyProcessWorker(ProcessSpec spec, IpcLimits limits, ProcessPolicy policy,
                                         std::filesystem::path trusted_launcher)
    : capacity_(configured_admission_capacity(spec.max_frame_size, limits)),
      handshake_limit_(limits.max_handshake_size), policy_(std::move(policy)),
      launcher_(std::move(trusted_launcher)), worker_(std::move(spec)) {}
Status PolicyProcessWorker::start() {
    return worker_.start_with_policy_limits(handshake_limit_, capacity_, false, &policy_, &launcher_);
}
Response PolicyProcessWorker::request(std::span<const std::byte> payload) { return worker_.request_with_capacity(payload, capacity_); }
Response PolicyProcessWorker::request_with_timeout_action(std::span<const std::byte> payload, TimeoutAction action) {
    if (action != TimeoutAction::terminate_worker && action != TimeoutAction::keep_worker)
        return {{ErrorCode::invalid_configuration,"unknown timeout action"},0,{}};
    return worker_.request_with_policy(payload, capacity_, {}, action == TimeoutAction::keep_worker);
}
Response PolicyProcessWorker::request_with_hard_cancel(std::span<const std::byte> payload, std::stop_token token) { return worker_.request_with_cancel(payload, capacity_, token); }
} // namespace Workers::process
