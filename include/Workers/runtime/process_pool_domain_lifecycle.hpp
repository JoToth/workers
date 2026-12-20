#pragma once

#include <Workers/runtime/process_pool_admission.hpp>
#include <Workers/runtime/process_pool_supervisor.hpp>

namespace Workers::runtime {

// v0.7.0 Slice 16: host-side orchestration boundary for a DomainTree subtree
// and its non-owning process/supervisor bindings. This coordinates starts
// through the bound ProcessPoolAdmission facade with teardown, joins the
// monitor, and stops/reaps all pool children before invalidating the subtree.
// Direct ProcessPool::start() and other independently created admission facades
// are trusted host APIs, NOT automatically synchronized with this coordinator.
// Callers must route managed admission/teardown through the bound facade.
// This is not a kernel-level DomainTree hook; all bound objects must outlive it.
class ProcessPoolDomainLifecycle final {
public:
    ProcessPoolDomainLifecycle(DomainTree& tree, DomainHandle subtree,
                               ProcessPoolAdmission& admission,
                               ProcessPoolSupervisor& supervisor,
                               process::ProcessPool& pool) noexcept;

    [[nodiscard]] process::Status start();
    // Drains same-tree delivery callbacks before revoking bound admission
    // and completing OS cleanup synchronously. Same-tree callback teardown
    // is rejected before mutation. Cross-tree callback dependency cycles and
    // concurrent direct monitor control remain host responsibilities.
    [[nodiscard]] process::Status stop_subtree();

private:
    DomainTree& tree_;
    DomainHandle subtree_;
    ProcessPoolAdmission& admission_;
    ProcessPoolSupervisor& supervisor_;
    process::ProcessPool& pool_;
};

} // namespace Workers::runtime
