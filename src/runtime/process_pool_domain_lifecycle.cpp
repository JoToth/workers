#include "callback_reservation.hpp"
#include <Workers/runtime/process_pool_domain_lifecycle.hpp>

namespace Workers::runtime {

ProcessPoolDomainLifecycle::ProcessPoolDomainLifecycle(DomainTree& tree, DomainHandle subtree,
                                                       ProcessPoolAdmission& admission,
                                                       ProcessPoolSupervisor& supervisor,
                                                       process::ProcessPool& pool) noexcept
    : tree_(tree), subtree_(subtree), admission_(admission),
      supervisor_(supervisor), pool_(pool) {}

process::Status ProcessPoolDomainLifecycle::start() {
    if (!admission_.belongs_to_subtree(tree_, subtree_)) {
        return {process::ErrorCode::invalid_configuration,
                "process pool admission does not belong to the selected subtree"};
    }
    return admission_.start();
}

// Fail closed for all startup through this admission facade, then wait for
// the monitor to stop scheduling ticks, and only then stop/reap every owned
// OS child. Invalidate the logical domain after its resources are reclaimed.
// revoke() waits for any in-flight authorized admission start, ensuring the
// teardown cannot return while that start might still create a child.
process::Status ProcessPoolDomainLifecycle::stop_subtree() {
    // Drain same-tree callbacks before touching admission, monitor or pool.
    // Monitor ticks do not enter this dispatch gate; after draining, keep it through logical
    // invalidation so no new same-tree callback can race child retirement.
    std::unique_lock dispatch_lock(tree_.dispatch_mutex_);
    if (!Workers::detail::CallbackReservation::drain(dispatch_lock, tree_.dispatch_depth_)) {
        return {process::ErrorCode::invalid_configuration, "subtree shutdown from tree callback"};
    }
    if (!admission_.belongs_to_subtree(tree_, subtree_)) {
        return {process::ErrorCode::invalid_configuration,
                "process pool admission does not belong to the selected subtree"};
    }
    admission_.revoke();
    (void)supervisor_.stop();
    const auto result = pool_.shutdown();
    if (!tree_.stop_subtree(subtree_)) {
        return {process::ErrorCode::invalid_configuration, "process pool subtree is not live"};
    }
    return result;
}

} // namespace Workers::runtime
