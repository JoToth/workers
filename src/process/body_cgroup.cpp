#include "body_cgroup.hpp"
#include "../runtime/cgroup_mount_mapping.hpp"
#include "../runtime/cpuset.hpp"
#include <sys/wait.h>
#include <limits.h>

namespace Workers::process::detail {
Status BodyCgroup::pin(const Options& options, std::size_t count) {
    using namespace runtime::detail;
    if ((options.mode != execution::CgroupMode::domain && options.mode != execution::CgroupMode::threaded) ||
        (options.mode == execution::CgroupMode::threaded && options.maximum_memory_bytes) ||
        !safe_cgroup_membership_path(options.path) || !count || count > PIPE_BUF ||
        (!options.maximum_memory_bytes && !options.maximum_processes && !options.cpu_quota_us && options.cpus.empty()) ||
        !valid_cpu_list(options.cpus) ||
        (options.maximum_memory_bytes && !*options.maximum_memory_bytes) ||
        (options.maximum_processes && *options.maximum_processes < count) ||
        (!options.cpu_quota_us && options.cpu_period_us != 100000) ||
        (options.cpu_quota_us && (*options.cpu_quota_us < 1000 || options.cpu_period_us < 1000 || options.cpu_period_us > 1000000)))
        return {ErrorCode::invalid_configuration, "invalid cgroup options"};
    options_ = options;
    std::sort(options_.cpus.begin(), options_.cpus.end());
    options_.error_handlers.reset();
    std::ifstream mountinfo("/proc/self/mountinfo");
    const auto mounts = parse_cgroup_mounts(mountinfo);
    CgroupLocation location;
    std::string hierarchy;
    if (!selected_cgroup_hierarchy(options.path, hierarchy) || hierarchy == "/" ||
        resolve_cgroup_membership(mounts, hierarchy, location) != 0)
        return denied("not a verified non-root cgroup v2 group");
    directory_.reset(::open(options.path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    // resolve_cgroup_membership can choose an equivalent bind alias; pin
    // the actual selected mount and compare its inode to the resolution.
    struct statx selected{};
    if (directory_.value < 0 || ::statx(directory_.value, "", AT_EMPTY_PATH,
            STATX_INO | STATX_MNT_ID, &selected) != 0 ||
        (selected.stx_mask & (STATX_INO | STATX_MNT_ID)) != (STATX_INO | STATX_MNT_ID) ||
        !same_cgroup_inode(selected, location.identity)) return denied("cannot pin cgroup directory");
    identity_ = selected;
    if (!limits_match()) return denied("cgroup limits or native type do not match");
    // Check the actual migration file before any child is created.
    Fd procs;
    procs.reset(control(options.mode == execution::CgroupMode::threaded ? "cgroup.threads" : "cgroup.procs", O_WRONLY));
    if (procs.value < 0) return denied("cgroup migration not delegated");
    return {};
}

Status BodyCgroup::prepare(const Options& options, std::size_t count, const struct statx* expected) {
    if (options.mode != execution::CgroupMode::domain) return {ErrorCode::invalid_configuration, "process requires a domain cgroup"};
    auto status = pin(options, count);
    if (!status) return status;
    if (expected && (identity_.stx_mnt_id != expected->stx_mnt_id ||
        !runtime::detail::same_cgroup_inode(identity_, *expected))) return denied("cgroup handle identity changed");
    return prepare_affinity(count);
}

Status BodyCgroup::prepare_affinity(std::size_t count) {
    if (!count || count > PIPE_BUF) return {ErrorCode::invalid_configuration, "invalid startup member count"};
    pids_.reserve(count);
    count_ = count;
    if (!gate_.prepare(count)) return {ErrorCode::spawn_failed, "cannot create internal startup gate"};
    return {};
}

Status BodyCgroup::pin_ancestor(const Options& options, std::size_t count, const struct statx& expected) {
    auto ancestor = std::make_unique<BodyCgroup>();
    auto status = ancestor->pin(options, count);
    if (!status) return status;
    if (ancestor->identity_.stx_mnt_id != expected.stx_mnt_id ||
        !runtime::detail::same_cgroup_inode(ancestor->identity_, expected)) return denied("ancestor identity changed");
    ancestors_.push_back(std::move(ancestor));
    return {};
}

Status BodyCgroup::attach(pid_t pid) {
    if (pids_.size() >= count_) return denied("unexpected cgroup member");
    if (directory_.value >= 0 && (options_.mode != execution::CgroupMode::domain || !write_member("cgroup.procs", pid) || !member(pid)))
        return denied("cannot verify child cgroup membership");
    if (observe_affinity_) {
        auto status = Workers::detail::native_affinity(requested_, strict_, members_[pids_.size()], pid);
        if (status != Workers::detail::NativeAffinityResult::ok) return {status == Workers::detail::NativeAffinityResult::invalid ? ErrorCode::invalid_configuration : ErrorCode::spawn_failed, "child affinity failed"};
    }
    pids_.push_back(pid);
    return {};
}

bool BodyCgroup::write_member(const char* control_name, pid_t id) const {
    Fd file;
    file.reset(control(control_name, O_WRONLY));
    const auto text = std::to_string(id);
    ssize_t written;
    do { written = file.value < 0 ? -1 : ::write(file.value, text.data(), text.size()); }
    while (file.value >= 0 && written < 0 && errno == EINTR);
    return written == static_cast<ssize_t>(text.size());
}

Status BodyCgroup::attach_current_thread(pid_t& tid) {
    if (options_.mode != execution::CgroupMode::threaded) return denied("thread requires a threaded cgroup");
    tid = ::gettid();
    if (tid == ::getpid() || !write_member("cgroup.threads", tid) || !thread_member(tid))
        return denied("cannot verify host thread membership");
    return {};
}

Status BodyCgroup::verify_threads(const std::vector<pid_t>& tids) const {
    using namespace runtime::detail;
    struct statx current{};
    if (options_.mode != execution::CgroupMode::threaded || tids.empty() ||
        !effective_cgroup_directory(options_.path, identity_.stx_mnt_id, current) ||
        !same_cgroup_inode(current, identity_) || !limits_match() || !task_count_within_limit())
        return denied("thread cgroup changed during startup");
    for (auto tid : tids) if (!thread_member(tid)) return denied("thread membership changed during startup");
    return {};
}

bool BodyCgroup::thread_member(pid_t tid) const {
    using namespace runtime::detail;
    std::ifstream input("/proc/self/task/" + std::to_string(tid) + "/cgroup");
    std::string path;
    CgroupLocation actual;
    std::ifstream mountinfo("/proc/self/mountinfo");
    return unified_membership(input, path) == 0 &&
        resolve_cgroup_membership(parse_cgroup_mounts(mountinfo), path, actual) == 0 &&
        same_cgroup_inode(actual.identity, identity_);
}

Status BodyCgroup::release() {
    if (pids_.size() != count_) return denied("incomplete startup membership");
    if (directory_.value >= 0) {
        if (!limits_match() || !task_count_within_limit()) return denied("cgroup changed during startup");
        for (auto pid : pids_) if (!member(pid)) return denied("cgroup membership changed during startup");
    }
    for (const auto& ancestor : ancestors_) {
        if (!ancestor->limits_match() || !ancestor->task_count_within_limit()) return denied("ancestor cgroup changed or task limit exceeded");
    }
    if (!gate_.release()) return {ErrorCode::spawn_failed, "startup gate release failed"};
    return {};
}

bool BodyCgroup::await_release() noexcept {
    directory_.reset();
    ancestors_.clear();
    return gate_.await_release();
}

void BodyCgroup::cancel() noexcept { gate_.cancel(); }

Status BodyCgroup::denied(const char* reason) { return {ErrorCode::policy_verification_failed, reason}; }

int BodyCgroup::control(const char* name, int mode) const noexcept {
    int fd = ::openat(directory_.value, name, mode | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return -1;
    struct statx info{};
    struct statfs fs{};
    if (::statx(fd, "", AT_EMPTY_PATH, STATX_TYPE | STATX_MNT_ID, &info) != 0 ||
        (info.stx_mask & (STATX_TYPE | STATX_MNT_ID)) != (STATX_TYPE | STATX_MNT_ID) ||
        !S_ISREG(info.stx_mode) || info.stx_mnt_id != identity_.stx_mnt_id ||
        ::fstatfs(fd, &fs) != 0 || fs.f_type != CGROUP2_SUPER_MAGIC) {
        ::close(fd); return -1;
    }
    return fd;
}

bool BodyCgroup::matches(const char* name, const std::string& expected) const {
    Fd file; file.reset(control(name, O_RDONLY));
    if (file.value < 0) return false;
    std::array<char, 128> data{};
    ssize_t n;
    do { n = ::read(file.value, data.data(), data.size()); } while (n < 0 && errno == EINTR);
    return n > 0 && n < static_cast<ssize_t>(data.size()) &&
        std::string_view(data.data(), static_cast<std::size_t>(n)) == expected + '\n';
}

std::optional<std::vector<std::size_t>> BodyCgroup::effective_cpus() const {
    Fd file; file.reset(control("cpuset.cpus.effective", O_RDONLY));
    return runtime::detail::read_cpu_list(file.value);
}

bool BodyCgroup::limits_match() const {
    if (!options_.cpus.empty()) {
        Fd file; file.reset(control("cpuset.cpus", O_RDONLY));
        auto configured = runtime::detail::read_cpu_list(file.value);
        auto effective = effective_cpus();
        if (!configured || *configured != options_.cpus || !effective || effective->empty() ||
            !std::includes(configured->begin(), configured->end(), effective->begin(), effective->end()) ||
            (options_.strict_affinity && *configured != *effective)) return false;
    }
    return matches("cgroup.type", options_.mode == execution::CgroupMode::threaded ? "threaded" : "domain") &&
        (!options_.maximum_memory_bytes || matches("memory.max", std::to_string(*options_.maximum_memory_bytes))) &&
        (!options_.maximum_processes || matches("pids.max", std::to_string(*options_.maximum_processes))) &&
        (!options_.cpu_quota_us || matches("cpu.max", std::to_string(*options_.cpu_quota_us) + ' ' + std::to_string(options_.cpu_period_us)));
}

// The pids controller does not prohibit organizational migrations over
// pids.max. Verify actual task count after all migrations, before release.
bool BodyCgroup::task_count_within_limit() const {
    if (!options_.maximum_processes) return true;
    Fd file; file.reset(control("pids.current", O_RDONLY));
    if (file.value < 0) return false;
    std::array<char, 128> data{};
    ssize_t n;
    do { n = ::read(file.value, data.data(), data.size()); } while (n < 0 && errno == EINTR);
    if (n <= 1 || n >= static_cast<ssize_t>(data.size()) || data[n-1] != '\n') return false;
    std::uint64_t current{};
    const auto parsed = std::from_chars(data.data(), data.data()+n-1, current);
    return parsed.ec == std::errc{} && parsed.ptr == data.data()+n-1 && current <= *options_.maximum_processes;
}

bool BodyCgroup::member(pid_t pid) const {
    using namespace runtime::detail;
    siginfo_t info{};
    int observed;
    do { observed = ::waitid(P_PID, static_cast<id_t>(pid), &info, WEXITED | WNOHANG | WNOWAIT); }
    while (observed < 0 && errno == EINTR);
    if (observed != 0 || info.si_pid != 0) return false;
    std::ifstream input("/proc/" + std::to_string(pid) + "/cgroup");
    std::string path;
    CgroupLocation actual;
    std::ifstream mountinfo("/proc/self/mountinfo");
    return unified_membership(input, path) == 0 &&
        resolve_cgroup_membership(parse_cgroup_mounts(mountinfo), path, actual) == 0 &&
        same_cgroup_inode(actual.identity, identity_);
}
} // namespace Workers::process::detail
