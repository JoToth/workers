#include <Workers/runtime/process_pool_admission.hpp>

namespace Workers::runtime {

ProcessPoolAdmission::ProcessPoolAdmission(DomainTree& tree, DomainHandle domain,
                                           WorkerHandle worker, process::ProcessPool& pool) noexcept
    : tree_(tree), domain_(domain), worker_(worker), pool_(pool) {}

process::Status ProcessPoolAdmission::start() {
    std::scoped_lock guard(admission_mutex_);
    if (revoked_) {
        return {process::ErrorCode::invalid_configuration,
                "process pool admission revoked by subtree teardown"};
    }
    if (!tree_.can_spawn_process(domain_, worker_)) {
        return {process::ErrorCode::invalid_configuration,
                "process pool admission rejected: domain/worker ownership or process_spawn grant"};
    }
    return pool_.start();
}

bool ProcessPoolAdmission::belongs_to_subtree(const DomainTree& tree,
                                              DomainHandle subtree) const {
    return &tree == &tree_ &&
           (domain_ == subtree || tree_.is_ancestor(subtree, domain_));
}

void ProcessPoolAdmission::revoke() {
    std::scoped_lock guard(admission_mutex_);
    revoked_ = true;
}

} // namespace Workers::runtime
