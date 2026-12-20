#include "cgroup_access.hpp"
#include "cgroup_lifetime.hpp"
#if WORKERS_ENABLE_PROCESS_RUNTIME
#include "process_start_status.hpp"
#include "../process/body_cgroup.hpp"
#include "../runtime/cgroup_mount_mapping.hpp"
#include "../runtime/cpuset.hpp"
#include <algorithm>
#include <unistd.h>
#endif

namespace Workers::execution::detail {
struct CgroupState : CgroupLifetime {
#if WORKERS_ENABLE_PROCESS_RUNTIME
    const pid_t owner{::getpid()};
    int directory{-1};
    struct statx identity{};
    CgroupOptions options;
    std::vector<std::size_t> requested_cpus;
    std::optional<AffinityReport> affinity;
    bool owned{}, branch{};
    int parent_directory{-1};
    struct statx parent_identity{};
    std::string parent_path, name;
    std::shared_ptr<CgroupState> parent;
    Status provision{};
    bool local() const noexcept { return owner == ::getpid(); }
    void close_pin() noexcept {
        if (local()) {
            if (directory >= 0) ::close(directory);
            if (parent_directory >= 0) ::close(parent_directory);
        }
        directory = parent_directory = -1;
    }
    Status status_locked() const noexcept {
        if (auto s = CgroupLifetime::status_locked(); !s) return s;
        return provision;
    }
    ~CgroupState() { close_pin(); }
#else
    bool local() const noexcept { return true; }
    void close_pin() noexcept {}
#endif
};
struct CgroupUse {
    explicit CgroupUse(std::shared_ptr<CgroupState> s) : state(std::move(s)) { state->acquire_locked(); }
    ~CgroupUse() {
        if (!state->local()) return;
        std::lock_guard lock(state->mutex);
        state->release_locked();
    }
    CgroupUse(const CgroupUse&) = delete;
    CgroupUse& operator=(const CgroupUse&) = delete;
    std::shared_ptr<CgroupState> state;
};
Result<std::shared_ptr<CgroupUse>> CgroupAccess::reserve(const CgroupHandle& handle) {
    auto s = handle.state_;
    if (!s || !s->local()) return handle.status();
    std::lock_guard lock(s->mutex);
    if (auto status = s->status_locked(); !status) return status;
#if WORKERS_ENABLE_PROCESS_RUNTIME
    if (s->branch) return Status{ErrorCode::invalid_configuration, Phase::configuration};
#endif
    return std::make_shared<CgroupUse>(s);
}
Status CgroupAccess::validate_target(const CgroupHandle& handle, Placement placement) {
    auto s = handle.state_;
    if (!s || !s->local()) return handle.status();
    std::lock_guard lock(s->mutex);
    if (auto status = s->status_locked(); !status) return status;
#if WORKERS_ENABLE_PROCESS_RUNTIME
    if (s->branch) return {ErrorCode::invalid_configuration, Phase::configuration};
    if ((placement == Placement::host && s->options.mode == CgroupMode::threaded) ||
        ((placement == Placement::child || placement == Placement::process_group) && s->options.mode == CgroupMode::domain)) return {};
    return {ErrorCode::invalid_configuration, Phase::configuration};
#else
    (void)placement;
    return {ErrorCode::unsupported_feature, Phase::configuration};
#endif
}
#if WORKERS_ENABLE_PROCESS_RUNTIME
Status CgroupAccess::prepare_threads(const CgroupHandle& handle, process::detail::BodyCgroup& group, std::size_t count) {
    auto s = handle.state_;
    if (!s || !s->local()) return handle.status();
    std::lock_guard lock(s->mutex);
    if (auto status = s->status_locked(); !status) return status;
    if (s->branch || s->options.mode != CgroupMode::threaded) return {ErrorCode::invalid_configuration, Phase::configuration};
    auto pinned = group.pin(s->options, count);
    if (!pinned) return process_start_status(pinned);
    if (group.identity().stx_mnt_id != s->identity.stx_mnt_id ||
        !runtime::detail::same_cgroup_inode(group.identity(), s->identity))
        return {ErrorCode::policy_verification_failed, Phase::startup};
    return {};
}
Status CgroupAccess::prepare(const CgroupHandle& handle, process::detail::BodyCgroup& gate, std::size_t count) {
    auto s = handle.state_;
    if (!s || !s->local()) return handle.status();
    std::lock_guard lock(s->mutex);
    if (auto status = s->status_locked(); !status) return status;
    if (s->branch) return {ErrorCode::invalid_configuration, Phase::configuration};
    auto prepared = gate.prepare(s->options, count, &s->identity);
    if (!prepared) return process_start_status(prepared);
    for (auto parent = s->parent; parent; parent = parent->parent) {
        std::lock_guard parent_lock(parent->mutex);
        if (auto status = parent->status_locked(); !status) return status;
        auto verified = gate.pin_ancestor(parent->options, count, parent->identity);
        if (!verified) return process_start_status(verified);
    }
    return {};
}
namespace {
using namespace runtime::detail;
struct Registry {
    std::mutex mutex;
    pid_t owner{::getpid()};
    std::vector<std::weak_ptr<CgroupState>> external;
    std::vector<std::shared_ptr<CgroupState>> owned;
    void refresh_locked() {
        if (owner != ::getpid()) {
            external.clear(); owned.clear(); owner = ::getpid();
        }
        std::erase_if(external, [](const auto& entry) { return entry.expired(); });
    }
};
Registry& registry() { static Registry value; return value; }
struct Fd {
    int value{-1};
    explicit Fd(int fd = -1) : value(fd) {}
    ~Fd() { if (value >= 0) ::close(value); }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    int release() noexcept { return std::exchange(value, -1); }
};
constexpr Status invalid{ErrorCode::invalid_configuration, Phase::configuration};
constexpr Status denied{ErrorCode::policy_verification_failed, Phase::provision};
constexpr Status pending{ErrorCode::cleanup_pending, Phase::cleanup};
Status native_error(int error) noexcept {
    if (error == EACCES || error == EPERM || error == EROFS) return {ErrorCode::permission_denied, Phase::provision};
    if (error == EEXIST || error == EBUSY || error == ENOTEMPTY) return {ErrorCode::busy, Phase::provision};
    if (error == ENOMEM || error == ENOSPC || error == EDQUOT) return {ErrorCode::resource_exhausted, Phase::provision};
    return {ErrorCode::component_error, Phase::provision};
}
bool same(const struct statx& a, const struct statx& b) noexcept {
    return a.stx_mnt_id == b.stx_mnt_id && same_cgroup_inode(a, b);
}
bool directory_at(int fd, const char* name, struct statx& identity, int flags = AT_SYMLINK_NOFOLLOW) noexcept {
    constexpr auto mask = STATX_TYPE | STATX_INO | STATX_MNT_ID;
    return ::statx(fd, name, flags, mask, &identity) == 0 && (identity.stx_mask & mask) == mask && S_ISDIR(identity.stx_mode);
}
bool path_matches(const std::string& path, const struct statx& expected) noexcept {
    struct statx actual{};
    return effective_cgroup_directory(path, expected.stx_mnt_id, actual) && same(actual, expected);
}
bool parent_matches(const CgroupState& s) noexcept {
    return s.parent_directory >= 0 && verify_pinned_cgroup(s.parent_directory, s.parent_identity) == 0 &&
        path_matches(s.parent_path, s.parent_identity);
}
bool child_matches(const CgroupState& s) noexcept {
    struct statx actual{};
    return s.directory >= 0 && parent_matches(s) && verify_pinned_cgroup(s.directory, s.identity) == 0 &&
        directory_at(s.parent_directory, s.name.c_str(), actual) && same(actual, s.identity) &&
        path_matches(s.options.path, s.identity);
}
Status remove_native(CgroupState& s) noexcept {
    if (!child_matches(s)) return pending;
    if (::unlinkat(s.parent_directory, s.name.c_str(), AT_REMOVEDIR) == 0) return {};
    if (errno == EBUSY || errno == ENOTEMPTY) return {ErrorCode::busy, Phase::cleanup};
    return pending;
}
void release_parent(CgroupState& s) {
    if (!s.parent) return;
    auto parent = std::move(s.parent);
    std::lock_guard lock(parent->mutex);
    parent->release_locked();
}
bool valid_create(const CgroupCreateOptions& o) noexcept {
    if (o.parent.specified() == !o.delegated_path.empty() || o.name.empty() || o.name.size() > 128 ||
        !std::all_of(o.name.begin(), o.name.end(), [](unsigned char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
        })) return false;
    if (!o.parent.specified() && !safe_cgroup_membership_path(o.delegated_path)) return false;
    if (o.mode != CgroupMode::domain && o.mode != CgroupMode::threaded) return false;
    if (o.mode == CgroupMode::threaded && (o.maximum_memory_bytes || o.maximum_processes)) return false;
    if (!o.maximum_memory_bytes && !o.maximum_processes && !o.cpu_quota_us && o.cpus.empty()) return false;
    if (!Workers::detail::valid_affinity(o.cpus) || !std::all_of(o.cpus.begin(),o.cpus.end(),[](auto cpu){return cpu<CPU_SETSIZE;})) return false;
    if ((o.maximum_memory_bytes && !*o.maximum_memory_bytes) || (o.maximum_processes && !*o.maximum_processes) ||
        (!o.cpu_quota_us && o.cpu_period_us != 100000) ||
        (o.cpu_quota_us && (*o.cpu_quota_us < 1000 || o.cpu_period_us < 1000 || o.cpu_period_us > 1000000))) return false;
    if (o.maximum_memory_bytes) {
        const auto page = ::sysconf(_SC_PAGESIZE);
        if (page <= 0 || *o.maximum_memory_bytes % static_cast<std::uint64_t>(page)) return false;
    }
    return true;
}
bool same_options(const CgroupState& s, const CgroupCreateOptions& o) noexcept {
    return s.options.mode == o.mode && s.branch == o.allow_children && s.options.maximum_memory_bytes == o.maximum_memory_bytes &&
        s.options.maximum_processes == o.maximum_processes && s.options.cpu_quota_us == o.cpu_quota_us &&
        s.options.cpu_period_us == o.cpu_period_us && s.requested_cpus == o.cpus && s.options.strict_affinity == o.strict_affinity;
}
// All control operations use the pinned, verified cgroupfs directory.
int control(const CgroupState& s, const char* name, int mode) noexcept {
    if (!child_matches(s)) return -1;
    Fd fd(::openat(s.directory, name, mode | O_CLOEXEC | O_NOFOLLOW));
    struct statx info{}; struct statfs fs{};
    constexpr auto mask = STATX_TYPE | STATX_MNT_ID;
    if (fd.value < 0 || ::statx(fd.value, "", AT_EMPTY_PATH, mask, &info) != 0 ||
        (info.stx_mask & mask) != mask || !S_ISREG(info.stx_mode) || info.stx_mnt_id != s.identity.stx_mnt_id ||
        ::fstatfs(fd.value, &fs) != 0 || fs.f_type != CGROUP2_SUPER_MAGIC) return -1;
    return fd.release();
}
bool write_control(const CgroupState& s, const char* name, const std::string& text) noexcept {
    Fd fd(control(s, name, O_WRONLY));
    if (fd.value < 0) return false;
    ssize_t n;
    do { n = ::write(fd.value, text.data(), text.size()); } while (n < 0 && errno == EINTR);
    return n == static_cast<ssize_t>(text.size());
}
bool controllers_match(const CgroupState& s) {
    Fd fd(control(s, "cgroup.subtree_control", O_RDONLY));
    if (fd.value < 0) return false;
    char buf[256]; ssize_t n;
    do { n = ::read(fd.value, buf, sizeof(buf)); } while (n < 0 && errno == EINTR);
    if (n <= 0 || n == sizeof(buf)) return false;
    std::istringstream input(std::string(buf, static_cast<std::size_t>(n)));
    std::string word; bool cpu=false, memory=false, pids=false, cpuset=false;
    while (input >> word) {
        if (word == "cpu") cpu=true;
        else if (word == "memory") memory=true;
        else if (word == "pids") pids=true;
        else if (word == "cpuset") cpuset=true;
        else return false;
    }
    return cpu == s.options.cpu_quota_us.has_value() && memory == s.options.maximum_memory_bytes.has_value() &&
        pids == s.options.maximum_processes.has_value() && cpuset == !s.options.cpus.empty();
}
// Parent is pinned and verified; never read a replacement path or a symlink.
std::optional<CpuList> parent_cpus(const CgroupState& s) {
    if (!parent_matches(s)) return std::nullopt;
    Fd fd(::openat(s.parent_directory, "cpuset.cpus.effective", O_RDONLY | O_CLOEXEC | O_NOFOLLOW));
    struct statx info{}; struct statfs fs{};
    constexpr auto mask = STATX_TYPE | STATX_MNT_ID;
    if (fd.value < 0 || ::statx(fd.value,"",AT_EMPTY_PATH,mask,&info)!=0 ||
        (info.stx_mask & mask)!=mask || !S_ISREG(info.stx_mode) || info.stx_mnt_id!=s.parent_identity.stx_mnt_id ||
        ::fstatfs(fd.value,&fs)!=0 || fs.f_type!=CGROUP2_SUPER_MAGIC) return std::nullopt;
    return read_cpu_list(fd.value);
}
bool capture_affinity(CgroupState& s, const process::detail::BodyCgroup& verified) {
    auto effective = verified.effective_cpus();
    if (!effective || effective->empty()) return s.requested_cpus.empty();
    AffinityReport report{s.requested_cpus,*effective,{*effective},{}};
    if (!s.requested_cpus.empty()) {
        if (!std::includes(s.requested_cpus.begin(),s.requested_cpus.end(),effective->begin(),effective->end())) return false;
        CpuList excluded;
        std::set_difference(s.requested_cpus.begin(),s.requested_cpus.end(),effective->begin(),effective->end(),std::back_inserter(excluded));
        if (!excluded.empty()) {
            if (s.options.strict_affinity) return false;
            report.warnings.push_back({{},0,s.requested_cpus,*effective,std::move(excluded),s.options.path});
        }
    }
    s.affinity=std::move(report);
    return true;
}
// Declared before the registry lock. Dispatch only after all locks have left
// scope, using the existing SyError delegate list, not stderr.
struct WarningDispatch {
    std::shared_ptr<syerror::DelegateList> handlers;
    std::shared_ptr<CgroupState> state;
    ~WarningDispatch() {
        if (!handlers || !state || !state->affinity) return;
        try {
            auto snapshot=handlers->snapshot();
            for (const auto& warning : state->affinity->warnings) for (const auto& handler : snapshot) {
                try { AffinityDiagnostic diagnostic(warning); handler->invoke(diagnostic); } catch (...) {}
            }
        } catch (...) {}
    }
};
Status configure(CgroupState& s) {
    const auto& o = s.options;
    if (o.mode == CgroupMode::threaded && !write_control(s, "cgroup.type", "threaded")) return denied;
    if ((!o.cpus.empty() && !write_control(s, "cpuset.cpus", format_cpu_list(o.cpus))) ||
        (o.maximum_memory_bytes && !write_control(s, "memory.max", std::to_string(*o.maximum_memory_bytes))) ||
        (o.maximum_processes && !write_control(s, "pids.max", std::to_string(*o.maximum_processes))) ||
        (o.cpu_quota_us && !write_control(s, "cpu.max", std::to_string(*o.cpu_quota_us) + ' ' + std::to_string(o.cpu_period_us)))) return denied;
    if (s.branch) {
        std::string controllers;
        if (o.maximum_memory_bytes) controllers += "+memory ";
        if (o.maximum_processes) controllers += "+pids ";
        if (o.cpu_quota_us) controllers += "+cpu ";
        if (!o.cpus.empty()) controllers += "+cpuset ";
        controllers.pop_back();
        if (!write_control(s, "cgroup.subtree_control", controllers) || !controllers_match(s)) return denied;
    }
    process::detail::BodyCgroup verified;
    auto result = verified.pin(o, 1);
    if (!result || !same(verified.identity(), s.identity) || !capture_affinity(s, verified)) return denied;
    return {};
}
} // namespace
#endif
} // namespace Workers::execution::detail
namespace Workers::execution {
Status CgroupHandle::status() const {
    if (!acquisition_) return acquisition_;
    if (!state_ || !state_->local()) return {ErrorCode::stale_handle};
    std::lock_guard lock(state_->mutex);
    return state_->status_locked();
}
Result<AffinityReport> CgroupHandle::affinity_report() const {
    if (auto valid=status(); !valid) return valid;
#if WORKERS_ENABLE_PROCESS_RUNTIME
    std::lock_guard lock(state_->mutex);
    if (auto valid=state_->status_locked(); !valid) return valid;
    if (state_->affinity) return *state_->affinity;
#endif
    return Status{ErrorCode::unsupported_feature};
}
Result<std::vector<std::size_t>> CgroupHandle::requested_affinity() const {
    if (auto valid=status(); !valid) return valid;
#if WORKERS_ENABLE_PROCESS_RUNTIME
    std::lock_guard lock(state_->mutex);
    if (auto valid=state_->status_locked(); !valid) return valid;
    return state_->requested_cpus;
#else
    return Status{ErrorCode::unsupported_feature};
#endif
}
Result<std::vector<std::size_t>> CgroupHandle::effective_affinity() const {
    auto report=affinity_report();
    if (!report) return report.status();
    return std::move(report->effective);
}
Status CgroupHandle::remove() const {
    if (!acquisition_) return acquisition_;
    if (!state_ || !state_->local()) return {ErrorCode::stale_handle};
#if WORKERS_ENABLE_PROCESS_RUNTIME
    auto& r = detail::registry();
    std::lock_guard registry_lock(r.mutex);
#endif
    std::lock_guard lock(state_->mutex);
    if (auto status = state_->can_retire_locked(); !status) return status;
#if WORKERS_ENABLE_PROCESS_RUNTIME
    if (state_->owned) {
        if (auto status = detail::remove_native(*state_); !status) return status;
        detail::release_parent(*state_);
        std::erase(r.owned, state_);
    } else {
        std::erase_if(r.external, [&](const auto& entry) { return entry.lock() == state_; });
    }
#endif
    (void)state_->retire_locked();
    state_->close_pin();
    return {};
}
CgroupHandle open_cgroup(CgroupOptions options) {
#if WORKERS_ENABLE_PROCESS_RUNTIME
    detail::WarningDispatch dispatch{std::move(options.error_handlers),{}};
    try {
        std::sort(options.cpus.begin(),options.cpus.end());
        auto& r = detail::registry();
        std::lock_guard lock(r.mutex); r.refresh_locked();
        for (const auto& s : r.owned) {
            if (s->options.path == options.path) return CgroupHandle(Status{ErrorCode::busy, Phase::provision});
        }
        process::detail::BodyCgroup pinned;
        auto status = pinned.pin(options, 1);
        if (!status) return CgroupHandle(detail::process_start_status(status));
        for (const auto& s : r.owned) {
            if (s->options.path == options.path || runtime::detail::same_cgroup_inode(s->identity, pinned.identity()))
                return CgroupHandle(Status{ErrorCode::busy, Phase::provision});
        }
        auto state = std::make_shared<detail::CgroupState>();
        state->requested_cpus = options.cpus;
        state->options = std::move(options);
        state->identity = pinned.identity();
        state->directory = pinned.duplicate_directory();
        if (state->directory < 0) return CgroupHandle(Status{ErrorCode::resource_exhausted, Phase::provision});
        if (!detail::capture_affinity(*state,pinned)) return CgroupHandle(detail::denied);
        r.external.emplace_back(state);
        dispatch.state=state;
        return CgroupHandle(std::move(state));
    } catch (const std::bad_alloc&) {
        return CgroupHandle(Status{ErrorCode::resource_exhausted, Phase::provision});
    } catch (...) {
        return CgroupHandle(Status{ErrorCode::component_error, Phase::provision});
    }
#else
    (void)options;
    return CgroupHandle(Status{ErrorCode::unsupported_feature, Phase::configuration});
#endif
}
CgroupHandle create_cgroup(CgroupCreateOptions options) {
#if WORKERS_ENABLE_PROCESS_RUNTIME
    using namespace detail;
    WarningDispatch dispatch{std::move(options.error_handlers),{}};
    try {
        if (!valid_create(options)) return CgroupHandle(invalid);
        std::sort(options.cpus.begin(),options.cpus.end());
        auto& r = registry();
        std::lock_guard registry_lock(r.mutex); r.refresh_locked();
        auto s = std::make_shared<CgroupState>();
        s->owned = true; s->branch = options.allow_children; s->name = options.name;
        auto parent = options.parent.state_;
        if (options.parent.specified()) {
            if (!parent || !parent->local()) return CgroupHandle(options.parent.status());
            std::lock_guard parent_lock(parent->mutex);
            if (auto status = parent->status_locked(); !status) return CgroupHandle(status);
            if (!parent->owned || !parent->branch || parent->options.mode != options.mode) return CgroupHandle(invalid);
            if (!child_matches(*parent)) return CgroupHandle(denied);
            if ((options.maximum_memory_bytes && !parent->options.maximum_memory_bytes) ||
                (options.maximum_processes && !parent->options.maximum_processes) ||
                (options.cpu_quota_us && !parent->options.cpu_quota_us) ||
                (!options.cpus.empty() && parent->options.cpus.empty())) return CgroupHandle(invalid);
            s->parent_path = parent->options.path;
            s->parent_identity = parent->identity;
            s->parent_directory = ::fcntl(parent->directory, F_DUPFD_CLOEXEC, 3);
        } else {
            s->parent_path = options.delegated_path;
            std::string hierarchy;
            if (!runtime::detail::selected_cgroup_hierarchy(s->parent_path, hierarchy) || hierarchy == "/") return CgroupHandle(denied);
            s->parent_directory = ::open(s->parent_path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
            if (s->parent_directory < 0 || !directory_at(s->parent_directory, "", s->parent_identity, AT_EMPTY_PATH) || !parent_matches(*s))
                return CgroupHandle(denied);
            for (const auto& existing : r.owned) {
                if (runtime::detail::same_cgroup_inode(existing->identity, s->parent_identity) || existing->options.path == s->parent_path)
                    return CgroupHandle(invalid); // cannot bypass the parent reservation
            }
        }
        if (s->parent_directory < 0) return CgroupHandle(Status{ErrorCode::resource_exhausted, Phase::provision});
        s->options = {s->parent_path + '/' + s->name, options.maximum_memory_bytes, options.maximum_processes,
                      options.cpu_quota_us, options.cpu_period_us, options.mode, options.cpus, options.strict_affinity, {}};
        s->requested_cpus=options.cpus;
        // Idempotent acquisition of our own named group; also recovers a lost
        // handle or a failed rollback. Never adopt an unknown native directory.
        for (const auto& existing : r.owned) {
            if (existing->name == s->name && runtime::detail::same_cgroup_inode(existing->parent_identity, s->parent_identity)) {
                if (!same_options(*existing, options) || existing->parent != parent) return CgroupHandle(Status{ErrorCode::busy, Phase::provision});
                if (existing->provision && !child_matches(*existing)) return CgroupHandle(denied);
                dispatch.state=existing;
                return CgroupHandle(existing);
            }
        }
        if (!parent_matches(*s)) return CgroupHandle(denied);
        if (!options.cpus.empty()) {
            auto allowed=parent_cpus(*s);
            if (!allowed) return CgroupHandle(denied);
            s->options.cpus=intersect_cpu_lists(options.cpus,*allowed);
            if (s->options.cpus.empty() || (options.strict_affinity && s->options.cpus!=options.cpus)) return CgroupHandle(invalid);
        }
        if (options.mode == CgroupMode::threaded && !parent) {
            Fd type(::openat(s->parent_directory, "cgroup.type", O_RDONLY | O_CLOEXEC | O_NOFOLLOW));
            char data[64]; ssize_t n;
            if (type.value < 0) return CgroupHandle(denied);
            do { n = ::read(type.value, data, sizeof(data)); } while (n < 0 && errno == EINTR);
            if (n <= 0 || (std::string_view(data, static_cast<std::size_t>(n)) != "domain threaded\n" &&
                           std::string_view(data, static_cast<std::size_t>(n)) != "threaded\n")) return CgroupHandle(invalid);
        }
        r.owned.reserve(r.owned.size() + 1); // no allocation after mkdir for ownership tracking
        if (::mkdirat(s->parent_directory, s->name.c_str(), 0755) != 0) return CgroupHandle(native_error(errno));
        r.owned.push_back(s);
        if (parent) {
            std::lock_guard parent_lock(parent->mutex);
            parent->acquire_locked(); s->parent = parent;
        }
        Status result = denied;
        try {
            s->directory = ::openat(s->parent_directory, s->name.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
            if (s->directory >= 0 && directory_at(s->directory, "", s->identity, AT_EMPTY_PATH) &&
                s->identity.stx_mnt_id == s->parent_identity.stx_mnt_id && child_matches(*s)) result = configure(*s);
        } catch (const std::bad_alloc&) { result = {ErrorCode::resource_exhausted, Phase::provision}; }
        catch (...) { result = {ErrorCode::component_error, Phase::provision}; }
        if (result) { dispatch.state=s; return CgroupHandle(s); }
        if (remove_native(*s)) {
            release_parent(*s); r.owned.pop_back(); return CgroupHandle(result);
        }
        s->provision = pending;
        return CgroupHandle(s);
    } catch (const std::bad_alloc&) {
        return CgroupHandle(Status{ErrorCode::resource_exhausted, Phase::provision});
    } catch (...) {
        return CgroupHandle(Status{ErrorCode::component_error, Phase::provision});
    }
#else
    (void)options;
    return CgroupHandle(Status{ErrorCode::unsupported_feature, Phase::configuration});
#endif
}
} // namespace Workers::execution
